#pragma once

#include "bsp/BspTypes.hpp"

#include <string_view>
#include <vector>

namespace dequake::bsp {

class EntityParser {
public:
    static std::vector<Entity> Parse(std::string_view entity_text);
};

} // namespace dequake::bsp