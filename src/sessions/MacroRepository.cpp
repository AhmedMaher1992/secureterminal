#include <map>

#include "sessions/Repositories.h"

namespace st::sessions {

using storage::ErrorKind;
using storage::Statement;
using storage::StorageError;

namespace {

MacroStep readStep(const Statement& s, int first) {
    MacroStep step;
    step.kind = macroStepFromDb(s.columnText(first)).value_or(MacroStepKind::Stop);
    step.text = s.columnText(first + 1);
    step.regex = s.columnBool(first + 2);
    step.timeoutMs = s.columnInt(first + 3);
    step.appendEnter = s.columnBool(first + 4);
    return step;
}

Macro readMacro(const Statement& s) {
    Macro m;
    m.id = s.columnText(0);
    m.name = s.columnText(1);
    m.description = s.columnText(2);
    m.createdAt = s.columnInt64(3);
    m.modifiedAt = s.columnInt64(4);
    return m;
}

constexpr const char* kMacroColumns = "id, name, description, created_at, modified_at";
constexpr const char* kButtonColumns = "id, label, session_id, action, macro_id, send_text, append_enter, sort_order, created_at, modified_at";

MacroButton readButton(const Statement& s) {
    MacroButton b;
    b.id = s.columnText(0);
    b.label = s.columnText(1);
    b.sessionId = s.columnOptionalText(2);
    b.action = buttonActionFromDb(s.columnText(3)).value_or(ButtonAction::SendText);
    b.macroId = s.columnOptionalText(4);
    b.sendText = s.columnText(5);
    b.appendEnter = s.columnBool(6);
    b.sortOrder = s.columnInt64(7);
    b.createdAt = s.columnInt64(8);
    b.modifiedAt = s.columnInt64(9);
    return b;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------- macros

std::vector<Macro> MacroRepository::loadAll() {
    std::vector<Macro> out;
    std::map<Id, std::size_t> index;
    Statement s = m_db.prepare(std::string("SELECT ") + kMacroColumns + " FROM macros ORDER BY name COLLATE NOCASE, id");
    while (s.step()) {
        index[s.columnText(0)] = out.size();
        out.push_back(readMacro(s));
    }
    Statement st = m_db.prepare("SELECT macro_id, kind, text, is_regex, timeout_ms, append_enter FROM macro_steps ORDER BY macro_id, position");
    while (st.step()) {
        if (const auto it = index.find(st.columnText(0)); it != index.end()) out[it->second].steps.push_back(readStep(st, 1));
    }
    return out;
}

std::optional<Macro> MacroRepository::get(const Id& id) {
    Statement s = m_db.prepare(std::string("SELECT ") + kMacroColumns + " FROM macros WHERE id = ?1");
    s.bind(1, id);
    if (!s.step()) return std::nullopt;
    Macro m = readMacro(s);
    Statement st = m_db.prepare("SELECT kind, text, is_regex, timeout_ms, append_enter FROM macro_steps WHERE macro_id = ?1 ORDER BY position");
    st.bind(1, id);
    while (st.step()) m.steps.push_back(readStep(st, 0));
    return m;
}

void MacroRepository::saveSteps(const Macro& m) {
    Statement d = m_db.prepare("DELETE FROM macro_steps WHERE macro_id = ?1");
    d.bind(1, m.id);
    d.run();
    Statement s = m_db.prepare(
        "INSERT INTO macro_steps(macro_id, position, kind, text, is_regex, timeout_ms, append_enter) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)");
    for (std::size_t i = 0; i < m.steps.size(); ++i) {
        const MacroStep& step = m.steps[i];
        s.reset();
        s.bind(1, m.id).bind(2, static_cast<std::int64_t>(i)).bind(3, toDb(step.kind)).bind(4, step.text).bind(5, step.regex);
        s.bind(6, step.timeoutMs).bind(7, step.appendEnter);
        s.run();
    }
}

void MacroRepository::insert(const Macro& m) {
    Statement s = m_db.prepare("INSERT INTO macros(id, name, description, created_at, modified_at) VALUES (?1, ?2, ?3, ?4, ?5)");
    s.bind(1, m.id).bind(2, m.name).bind(3, m.description).bind(4, m.createdAt).bind(5, m.modifiedAt);
    s.run();
    saveSteps(m);
}

void MacroRepository::update(const Macro& m) {
    Statement s = m_db.prepare("UPDATE macros SET name = ?2, description = ?3, modified_at = ?4 WHERE id = ?1");
    s.bind(1, m.id).bind(2, m.name).bind(3, m.description).bind(4, m.modifiedAt);
    s.run();
    if (m_db.changes() != 1) throw StorageError(ErrorKind::Misuse, "the macro to update does not exist");
    saveSteps(m);
}

bool MacroRepository::remove(const Id& id) {
    Statement s = m_db.prepare("DELETE FROM macros WHERE id = ?1");
    s.bind(1, id);
    s.run();
    return m_db.changes() == 1;
}

bool MacroRepository::nameExists(const std::string& name, const std::optional<Id>& excluding) {
    Statement s = m_db.prepare("SELECT 1 FROM macros WHERE name = ?1 COLLATE NOCASE AND id <> COALESCE(?2, '')");
    s.bind(1, name).bind(2, excluding);
    return s.step();
}

// --------------------------------------------------------------------------------------------------- buttons

std::vector<MacroButton> ButtonRepository::loadAll() {
    std::vector<MacroButton> out;
    Statement s = m_db.prepare(std::string("SELECT ") + kButtonColumns + " FROM macro_buttons ORDER BY sort_order, id");
    while (s.step()) out.push_back(readButton(s));
    return out;
}

std::optional<MacroButton> ButtonRepository::get(const Id& id) {
    Statement s = m_db.prepare(std::string("SELECT ") + kButtonColumns + " FROM macro_buttons WHERE id = ?1");
    s.bind(1, id);
    if (!s.step()) return std::nullopt;
    return readButton(s);
}

void ButtonRepository::insert(const MacroButton& b) {
    Statement s = m_db.prepare(
        "INSERT INTO macro_buttons(id, label, session_id, action, macro_id, send_text, append_enter, sort_order, created_at, modified_at) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)");
    s.bind(1, b.id).bind(2, b.label).bind(3, b.sessionId).bind(4, toDb(b.action)).bind(5, b.macroId).bind(6, b.sendText);
    s.bind(7, b.appendEnter).bind(8, b.sortOrder).bind(9, b.createdAt).bind(10, b.modifiedAt);
    s.run();
}

void ButtonRepository::update(const MacroButton& b) {
    Statement s = m_db.prepare(
        "UPDATE macro_buttons SET label = ?2, session_id = ?3, action = ?4, macro_id = ?5, send_text = ?6, append_enter = ?7, "
        "sort_order = ?8, modified_at = ?10 WHERE id = ?1");
    s.bind(1, b.id).bind(2, b.label).bind(3, b.sessionId).bind(4, toDb(b.action)).bind(5, b.macroId).bind(6, b.sendText);
    s.bind(7, b.appendEnter).bind(8, b.sortOrder).bind(10, b.modifiedAt);
    s.run();
    if (m_db.changes() != 1) throw StorageError(ErrorKind::Misuse, "the button to update does not exist");
}

bool ButtonRepository::remove(const Id& id) {
    Statement s = m_db.prepare("DELETE FROM macro_buttons WHERE id = ?1");
    s.bind(1, id);
    s.run();
    return m_db.changes() == 1;
}

std::int64_t ButtonRepository::nextSortOrder() {
    return m_db.queryInt("SELECT COALESCE(MAX(sort_order), -1) + 1 FROM macro_buttons").value_or(0);
}

std::int64_t ButtonRepository::count() { return m_db.queryInt("SELECT count(*) FROM macro_buttons").value_or(0); }

}  // namespace st::sessions
