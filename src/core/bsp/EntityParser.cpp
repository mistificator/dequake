#include "bsp/EntityParser.hpp"

#include <cctype>
#include <locale>
#include <sstream>

namespace dequake::bsp {

namespace {

std::optional<glm::vec3> ParseVec3(std::string_view text) {
    std::istringstream iss{ std::string(text) };
    iss.imbue(std::locale::classic());
    glm::vec3 v{ 0.0f };
    if (iss >> v.x >> v.y >> v.z) {
        return v;
    }
    return std::nullopt;
}

std::optional<float> ParseFloat(std::string_view text) {
    std::istringstream iss{ std::string(text) };
    iss.imbue(std::locale::classic());
    float val = 0.0f;
    if (iss >> val) {
        return val;
    }
    return std::nullopt;
}

std::optional<int> ParseInt(std::string_view text) {
    std::istringstream iss{ std::string(text) };
    iss.imbue(std::locale::classic());
    int val = 0;
    if (iss >> val) {
        return val;
    }
    return std::nullopt;
}

class EntityLexer {
public:
    explicit EntityLexer(std::string_view src) : src_(src) {}

    bool NextToken(std::string& out) {
        SkipWhitespaceAndComments();
        if (pos_ >= src_.size()) {
            return false;
        }

        const char c = src_[pos_];
        if (c == '{' || c == '}') {
            out.assign(1, c);
            ++pos_;
            return true;
        }

        if (c == '"') {
            ++pos_;
            const std::size_t start = pos_;
            while (pos_ < src_.size() && src_[pos_] != '"') {
                ++pos_;
            }
            out.assign(src_.substr(start, pos_ - start));
            if (pos_ < src_.size() && src_[pos_] == '"') {
                ++pos_;
            }
            return true;
        }

        const std::size_t start = pos_;
        while (pos_ < src_.size() && !std::isspace(static_cast<unsigned char>(src_[pos_])) &&
               src_[pos_] != '{' && src_[pos_] != '}' && src_[pos_] != '"') {
            ++pos_;
        }
        out.assign(src_.substr(start, pos_ - start));
        return true;
    }

private:
    void SkipWhitespaceAndComments() {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == '\0') {
                pos_ = src_.size();
                return;
            }
            if (std::isspace(static_cast<unsigned char>(c))) {
                ++pos_;
                continue;
            }
            if (c == '/' && pos_ + 1 < src_.size() && src_[pos_ + 1] == '/') {
                pos_ += 2;
                while (pos_ < src_.size() && src_[pos_] != '\n') {
                    ++pos_;
                }
                continue;
            }
            break;
        }
    }

    std::string_view src_;
    std::size_t pos_ = 0;
};

} // namespace

std::vector<Entity> EntityParser::Parse(std::string_view entity_text) {
    std::vector<Entity> entities;
    EntityLexer lexer(entity_text);
    std::string tok;
    int next_index = 0;

    while (lexer.NextToken(tok)) {
        if (tok != "{") {
            continue;
        }

        Entity ent;
        ent.index = next_index++;
        std::optional<float> single_angle;

        while (lexer.NextToken(tok)) {
            if (tok == "}") {
                break;
            }
            std::string key = tok;
            std::string value;
            if (!lexer.NextToken(value) || value == "}") {
                break;
            }

            if (key == "classname") {
                ent.classname = value;
            } else if (key == "origin") {
                ent.origin = ParseVec3(value);
            } else if (key == "angles") {
                ent.angles = ParseVec3(value);
            } else if (key == "angle") {
                single_angle = ParseFloat(value);
            } else if (key == "spawnflags") {
                if (const auto sf = ParseInt(value)) {
                    ent.spawnflags = *sf;
                }
            } else if (key == "model" && value.size() >= 2 && value[0] == '*') {
                ent.brush_model_index = ParseInt(std::string_view(value).substr(1));
            }

            ent.properties.emplace_back(std::move(key), std::move(value));
        }

        // Если задан только "angle" (yaw), переводим в (pitch, yaw, roll) по правилам Quake II
        if (!ent.angles && single_angle) {
            if (*single_angle == -1.0f) {
                ent.angles = glm::vec3(-90.0f, 0.0f, 0.0f); // Вверх
            } else if (*single_angle == -2.0f) {
                ent.angles = glm::vec3(90.0f, 0.0f, 0.0f);  // Вниз
            } else {
                ent.angles = glm::vec3(0.0f, *single_angle, 0.0f);
            }
        }

        entities.push_back(std::move(ent));
    }

    return entities;
}

} // namespace dequake::bsp