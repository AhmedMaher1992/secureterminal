#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "terminal/core/Cell.h"
#include "terminal/core/Unicode.h"

namespace st::term {

// Read-only, stable-id view of the lines a terminal currently holds. A line
// id never changes for the lifetime of the line, even as older lines scroll
// into history or are evicted, so selections and views can store ids.
class LineSource {
public:
    virtual ~LineSource() = default;

    [[nodiscard]] virtual std::int64_t firstLine() const noexcept = 0;  // oldest valid id
    [[nodiscard]] virtual std::int64_t endLine() const noexcept = 0;    // one past the newest
    [[nodiscard]] virtual int columns() const noexcept = 0;

    // Cells of line `id`. The span may reference `scratch` or internal storage;
    // it is valid until the next call or terminal mutation. May be shorter than
    // columns() (trailing blanks are not stored for history lines).
    [[nodiscard]] virtual std::span<const Cell> line(std::int64_t id, std::vector<Cell>& scratch,
                                                     bool& wrapped) const = 0;
    [[nodiscard]] virtual const ClusterTable& clusters() const noexcept = 0;
};

}  // namespace st::term
