#pragma once

#include "bsp/BspTypes.hpp"

#include <cstddef>
#include <span>

namespace dequake::bsp {

class BspParser {
public:
    static BspMap Parse(std::span<const std::byte> data);
};

} // namespace dequake::bsp