#include "sftp/SftpTransferManager.h"

#include <algorithm>

namespace st::sftp {

std::variant<TransferId, SftpError> SftpTransferManager::submit(TransferRequest request, std::string displayName, TransferId forcedId) {
    if (m_queue.size() >= m_options.maxPending) {
        return SftpError{SftpErrorKind::QueueFull, "Too many transfers are waiting; try again when some have finished.", {}};
    }
    Item item;
    item.id = forcedId != 0 ? forcedId : m_next;
    m_next = std::max(m_next, item.id) + 1;
    item.request = std::move(request);
    item.progress.id = item.id;
    item.progress.state = TransferState::Queued;
    item.progress.direction = item.request.direction;
    item.progress.name = std::move(displayName);
    const TransferId id = item.id;
    m_items.emplace(id, std::move(item));
    m_queue.push_back(id);
    prune(id);
    return id;
}

std::vector<TransferId> SftpTransferManager::promote() {
    std::vector<TransferId> promoted;
    while (!m_queue.empty() && static_cast<int>(activeCount()) < m_options.maxActive) {
        const TransferId id = m_queue.front();
        m_queue.pop_front();
        Item* item = find(id);
        if (item == nullptr || item->progress.state != TransferState::Queued) {
            continue;
        }
        item->progress.state = TransferState::Starting;
        m_startOrder.push_back(id);
        promoted.push_back(id);
    }
    return promoted;
}

bool SftpTransferManager::markRunning(TransferId id) {
    Item* item = find(id);
    if (item == nullptr || item->progress.state != TransferState::Starting) {
        return false;
    }
    item->progress.state = TransferState::Running;
    return true;
}

void SftpTransferManager::update(TransferId id, std::uint64_t bytesDone, std::uint64_t bytesTotal, std::uint32_t filesDone,
                                 std::uint32_t filesSkipped, const std::string& currentFile, double bytesPerSecond,
                                 std::chrono::milliseconds elapsed) {
    Item* item = find(id);
    if (item == nullptr || isFinal(item->progress.state)) {
        return;
    }
    auto& p = item->progress;
    p.bytesDone = bytesDone;
    p.bytesTotal = bytesTotal;
    p.filesDone = filesDone;
    p.filesSkipped = filesSkipped;
    p.currentFile = currentFile;
    p.bytesPerSecond = bytesPerSecond;
    p.elapsed = elapsed;
}

void SftpTransferManager::finish(Item& item, TransferState state) {
    item.progress.state = state;
    item.progress.bytesPerSecond = 0;
    std::erase(m_startOrder, item.id);
    std::erase(m_queue, item.id);
    prune(item.id);  // the item that just finished must stay readable for its final notification
}

bool SftpTransferManager::complete(TransferId id) {
    Item* item = find(id);
    if (item == nullptr || isFinal(item->progress.state)) {
        return false;
    }
    finish(*item, TransferState::Completed);
    return true;
}

bool SftpTransferManager::fail(TransferId id, SftpError error, std::string keptPartial) {
    Item* item = find(id);
    if (item == nullptr || isFinal(item->progress.state)) {
        return false;
    }
    item->progress.error = std::move(error);
    item->progress.keptPartial = std::move(keptPartial);
    finish(*item, TransferState::Failed);
    return true;
}

bool SftpTransferManager::markCancelled(TransferId id, std::string keptPartial) {
    Item* item = find(id);
    if (item == nullptr || isFinal(item->progress.state)) {
        return false;
    }
    item->progress.error = SftpError{SftpErrorKind::Cancelled, "The transfer was cancelled.", {}};
    item->progress.keptPartial = std::move(keptPartial);
    finish(*item, TransferState::Cancelled);
    return true;
}

std::optional<TransferState> SftpTransferManager::cancel(TransferId id) {
    Item* item = find(id);
    if (item == nullptr || isFinal(item->progress.state)) {
        return std::nullopt;
    }
    item->cancelRequested = true;
    if (item->progress.state == TransferState::Queued) {
        markCancelled(id);
        return TransferState::Cancelled;
    }
    item->progress.state = TransferState::Cancelling;
    return TransferState::Cancelling;
}

std::vector<TransferId> SftpTransferManager::cancelAll() {
    std::vector<TransferId> affected;
    for (auto& [id, item] : m_items) {
        if (!isFinal(item.progress.state)) {
            affected.push_back(id);
        }
    }
    for (TransferId id : affected) {
        cancel(id);
    }
    return affected;
}

const SftpTransferManager::Item* SftpTransferManager::find(TransferId id) const {
    const auto it = m_items.find(id);
    return it != m_items.end() ? &it->second : nullptr;
}

SftpTransferManager::Item* SftpTransferManager::find(TransferId id) {
    const auto it = m_items.find(id);
    return it != m_items.end() ? &it->second : nullptr;
}

std::vector<TransferId> SftpTransferManager::active() const { return m_startOrder; }

std::vector<TransferId> SftpTransferManager::nonFinal() const {
    std::vector<TransferId> out;
    for (const auto& [id, item] : m_items) {
        if (!isFinal(item.progress.state)) {
            out.push_back(id);
        }
    }
    return out;
}

std::size_t SftpTransferManager::activeCount() const { return m_startOrder.size(); }

void SftpTransferManager::prune(TransferId keep) {
    std::size_t finished = 0;
    for (const auto& [id, item] : m_items) {
        finished += isFinal(item.progress.state) ? 1 : 0;
    }
    for (auto it = m_items.begin(); it != m_items.end() && finished > m_options.maxFinished;) {
        if (isFinal(it->second.progress.state) && it->first != keep) {
            it = m_items.erase(it);
            --finished;
        } else {
            ++it;
        }
    }
}

}  // namespace st::sftp
