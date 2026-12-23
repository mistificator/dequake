#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace dequake::models {

struct Md2BakeFrameInput {
    std::string name;               // До 15 символов (напр. "stand01", "walk03")
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals; // Опционально (если пусто — вычисляются по треугольникам)
};

struct Md2BakeInput {
    std::string skin_virtual_path;              // Одиночный скин (фоллбэк, если skin_virtual_paths пуст)
    std::vector<std::string> skin_virtual_paths; // Массив скинов MD2 (индексы 0..N-1 для ent->s.skinnum)
    std::uint32_t skin_width = 1024;
    std::uint32_t skin_height = 1024;
    std::uint32_t max_vertices = 2048;          // Жёсткий лимит MD2 (<= 2048)
    std::vector<glm::vec2> uvs;                 // UV [0..1] (размер = число вершин в каждом кадре)
    std::vector<std::uint32_t> indices;         // Треугольники в OpenGL CCW (размер кратен 3)
    std::vector<Md2BakeFrameInput> frames;
};

struct Md2WriteStats {
    std::uint32_t input_vertices = 0;
    std::uint32_t input_triangles = 0;
    std::uint32_t final_skins = 0;
    std::uint32_t final_xyz_vertices = 0;
    std::uint32_t final_st_coords = 0;
    std::uint32_t final_triangles = 0;
    std::uint32_t final_frames = 0;
    std::size_t file_size_bytes = 0;
    bool decimated = false;
    bool used_meshoptimizer = false;
};

class Md2Writer {
public:
    static constexpr std::uint32_t kMaxMd2Vertices = 2048;
    static constexpr std::uint32_t kMaxMd2Triangles = 4096;

    // Собирает бинарный .md2 (IDP2 v8) в память, при необходимости выполняя децимацию под лимиты MD2
    static std::vector<std::byte> Build(
        const Md2BakeInput& input,
        Md2WriteStats* out_stats = nullptr);

    static Md2WriteStats SaveToFile(
        const std::filesystem::path& file_path,
        const Md2BakeInput& input);
};

} // namespace dequake::models
