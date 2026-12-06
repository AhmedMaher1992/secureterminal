#pragma once

#include <chrono>
#include <deque>
#include <map>
#include <optional>
#include <variant>
#include <vector>

#include "sftp/SftpTypes.h"

namespace st::sftp {

/// Bookkeeping and scheduling policy of the transfers of one SFTP connection. Pure logic (no I/O, no threads): the
/// worker that owns the connection drives it, so it needs no locking and can be tested without a server.
///
/// Policy: at most `maxActive` transfers run at once (default 2, conservative so interactive operations stay quick);
/// the rest wait in a FIFO queue that is itself bounded (`maxPending`). Finished transfers are kept for display up to
/// `maxFinished`, oldest dropped first, so memory stays bounded however many transfers a session performs.
class SftpTransferManager {
public:
    struct Options {
        int maxActive = 2;
        std::size_t maxPending = 1000;
        std::size_t maxFinished = 200;
    };
    struct Item {
        TransferId id = 0;
        TransferRequest request;
        TransferProgress progress;
        bool cancelRequested = false;
    };

    SftpTransferManager() = default;
    explicit SftpTransferManager(Options options) : m_options(options) {}

    void setMaxActive(int n) noexcept { m_options.maxActive = n < 1 ? 1 : n; }
    [[nodiscard]] int maxActive() const noexcept { return m_options.maxActive; }

    /// Adds a transfer in state Queued. QueueFull when `maxPending` transfers are already waiting.
    /// orcedId (non-zero) lets the caller allocate ids on another thread; otherwise ids are assigned here.
    [[nodiscard]] std::variant<TransferId, SftpError> submit(TransferRequest request, std::string displayName, TransferId forcedId = 0);

    /// Moves queued transfers to Starting while there is capacity; returns the ids that were promoted, in order.
    std::vector<TransferId> promote();

    /// Starting -> Running. False when the transfer is not Starting.
    bool markRunning(TransferId id);
    void update(TransferId id, std::uint64_t bytesDone, std::uint64_t bytesTotal, std::uint32_t filesDone, std::uint32_t filesSkipped,
                const std::string& currentFile, double bytesPerSecond, std::chrono::milliseconds elapsed);

    /// Terminal transitions. They are ignored for unknown or already final transfers (returns false).
    bool complete(TransferId id);
    bool fail(TransferId id, SftpError error, std::string keptPartial = {});
    bool markCancelled(TransferId id, std::string keptPartial = {});

    /// Requests cancellation. A queued transfer becomes Cancelled immediately; an active one becomes Cancelling and the
    /// worker must stop it at its next step. Returns the new state, or nullopt when unknown/already final.
    std::optional<TransferState> cancel(TransferId id);
    /// Cancels everything not final; returns the ids affected.
    std::vector<TransferId> cancelAll();

    [[nodiscard]] const Item* find(TransferId id) const;
    [[nodiscard]] Item* find(TransferId id);
    [[nodiscard]] std::vector<TransferId> active() const;  // Starting, Running or Cancelling, in start order
    [[nodiscard]] std::vector<TransferId> nonFinal() const; // everything not Completed/Failed/Cancelled
    [[nodiscard]] std::size_t queuedCount() const noexcept { return m_queue.size(); }
    [[nodiscard]] std::size_t activeCount() const;
    [[nodiscard]] bool idle() const { return m_queue.empty() && activeCount() == 0; }
    [[nodiscard]] std::size_t size() const noexcept { return m_items.size(); }

private:
    void finish(Item& item, TransferState state);
    void prune(TransferId keep);

    Options m_options;
    TransferId m_next = 1;
    std::map<TransferId, Item> m_items;   // ordered by id (= submission order)
    std::deque<TransferId> m_queue;       // Queued, FIFO
    std::vector<TransferId> m_startOrder; // started, not yet final
};

}  // namespace st::sftp
