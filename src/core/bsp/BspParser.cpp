#include "bsp/BspParser.hpp"
#include "bsp/EntityParser.hpp"
#include "io/BinaryReader.hpp"

#include <cstring>
#include <stdexcept>
#include <string>

namespace dequake::bsp {

namespace {

constexpr std::size_t kLumpCount = 19;

enum LumpIndex : std::size_t {
    LUMP_ENTITIES  = 0,
    LUMP_PLANES    = 1,
    LUMP_VERTEXES  = 2,
    LUMP_TEXINFO   = 5,
    LUMP_FACES     = 6,
    LUMP_EDGES     = 11,
    LUMP_SURFEDGES = 12,
    LUMP_MODELS    = 13
};

#pragma pack(push, 1)
struct RawLump {
    std::uint32_t offset;
    std::uint32_t length;
};

struct RawHeader {
    char magic[4];
    std::int32_t version;
    RawLump lumps[kLumpCount];
};

struct RawPlane {
    float normal[3];
    float dist;
    std::int32_t type;
};

struct RawVertex {
    float point[3];
};

struct RawTexInfo {
    float vecs[2][4];
    std::uint32_t flags;
    std::int32_t value;
    char texture[32];
    std::int32_t nexttexinfo;
};

struct RawFaceIbsp {
    std::uint16_t planenum;
    std::int16_t side;
    std::int32_t firstedge;
    std::int16_t numedges;
    std::int16_t texinfo;
    std::uint8_t styles[4];
    std::int32_t lightofs;
};

struct RawFaceQbsp {
    std::uint32_t planenum;
    std::int32_t side;
    std::int32_t firstedge;
    std::int32_t numedges;
    std::int32_t texinfo;
    std::uint8_t styles[4];
    std::int32_t lightofs;
};

struct RawEdgeIbsp {
    std::uint16_t v[2];
};

struct RawEdgeQbsp {
    std::uint32_t v[2];
};

struct RawModel {
    float mins[3];
    float maxs[3];
    float origin[3];
    std::int32_t headnode;
    std::int32_t firstface;
    std::int32_t numfaces;
};
#pragma pack(pop)

static_assert(sizeof(RawPlane) == 20);
static_assert(sizeof(RawVertex) == 12);
static_assert(sizeof(RawTexInfo) == 76);
static_assert(sizeof(RawFaceIbsp) == 20);
static_assert(sizeof(RawFaceQbsp) == 28);
static_assert(sizeof(RawEdgeIbsp) == 4);
static_assert(sizeof(RawEdgeQbsp) == 8);
static_assert(sizeof(RawModel) == 48);

template <typename RawT>
std::vector<RawT> ReadLumpArray(const io::BinaryReader& root, const RawLump& lump, const char* name) {
    if (lump.length % sizeof(RawT) != 0) {
        throw std::runtime_error(std::string("Misaligned BSP lump: ") + name);
    }
    auto sub = root.SubReader(lump.offset, lump.length);
    return sub.ReadArray<RawT>(lump.length / sizeof(RawT));
}

} // namespace

BspMap BspParser::Parse(std::span<const std::byte> data) {
    io::BinaryReader reader(data);
    const auto header = reader.Read<RawHeader>();

    BspMap map;
    if (std::memcmp(header.magic, "IBSP", 4) == 0) {
        if (header.version == 46) {
            throw std::runtime_error("Unsupported BSP: Quake III IBSP v46 (expected Quake II v38)");
        }
        if (header.version != 38) {
            throw std::runtime_error("Unsupported IBSP version: " + std::to_string(header.version));
        }
        map.format = BspFormat::IbspV38;
    } else if (std::memcmp(header.magic, "QBSP", 4) == 0) {
        if (header.version != 38) {
            throw std::runtime_error("Unsupported QBSP version: " + std::to_string(header.version));
        }
        map.format = BspFormat::QbspV38;
    } else {
        throw std::runtime_error("Unknown BSP magic (expected IBSP or QBSP)");
    }

    // 1. Entities
    {
        const auto& l = header.lumps[LUMP_ENTITIES];
        auto sub = reader.SubReader(l.offset, l.length);
        map.entity_lump_raw = sub.ReadString(l.length);
        map.entities = EntityParser::Parse(map.entity_lump_raw);
    }

    // 2. Planes
    {
        const auto raw = ReadLumpArray<RawPlane>(reader, header.lumps[LUMP_PLANES], "PLANES");
        map.planes.reserve(raw.size());
        for (const auto& p : raw) {
            map.planes.push_back(BspPlane{
                glm::vec3(p.normal[0], p.normal[1], p.normal[2]),
                p.dist,
                p.type
            });
        }
    }

    // 3. Vertices
    {
        const auto raw = ReadLumpArray<RawVertex>(reader, header.lumps[LUMP_VERTEXES], "VERTEXES");
        map.vertices.reserve(raw.size());
        for (const auto& v : raw) {
            map.vertices.emplace_back(v.point[0], v.point[1], v.point[2]);
        }
    }

    // 4. TexInfo
    {
        const auto raw = ReadLumpArray<RawTexInfo>(reader, header.lumps[LUMP_TEXINFO], "TEXINFO");
        map.texinfos.reserve(raw.size());
        for (const auto& t : raw) {
            const std::size_t len = ::strnlen(t.texture, sizeof(t.texture));
            map.texinfos.push_back(BspTexInfo{
                glm::vec4(t.vecs[0][0], t.vecs[0][1], t.vecs[0][2], t.vecs[0][3]),
                glm::vec4(t.vecs[1][0], t.vecs[1][1], t.vecs[1][2], t.vecs[1][3]),
                t.flags,
                t.value,
                std::string(t.texture, len),
                t.nexttexinfo
            });
        }
    }

    // 5. Faces (IBSP 16-bit vs QBSP 32-bit)
    if (map.format == BspFormat::IbspV38) {
        const auto raw = ReadLumpArray<RawFaceIbsp>(reader, header.lumps[LUMP_FACES], "FACES");
        map.faces.reserve(raw.size());
        for (const auto& f : raw) {
            map.faces.push_back(BspFace{
                f.planenum, f.side, f.firstedge, f.numedges, f.texinfo,
                { f.styles[0], f.styles[1], f.styles[2], f.styles[3] },
                f.lightofs
            });
        }
    } else {
        const auto raw = ReadLumpArray<RawFaceQbsp>(reader, header.lumps[LUMP_FACES], "FACES");
        map.faces.reserve(raw.size());
        for (const auto& f : raw) {
            map.faces.push_back(BspFace{
                f.planenum, f.side, f.firstedge, f.numedges, f.texinfo,
                { f.styles[0], f.styles[1], f.styles[2], f.styles[3] },
                f.lightofs
            });
        }
    }

    // 6. Edges (IBSP 16-bit vs QBSP 32-bit)
    if (map.format == BspFormat::IbspV38) {
        const auto raw = ReadLumpArray<RawEdgeIbsp>(reader, header.lumps[LUMP_EDGES], "EDGES");
        map.edges.reserve(raw.size());
        for (const auto& e : raw) {
            map.edges.push_back(BspEdge{ e.v[0], e.v[1] });
        }
    } else {
        const auto raw = ReadLumpArray<RawEdgeQbsp>(reader, header.lumps[LUMP_EDGES], "EDGES");
        map.edges.reserve(raw.size());
        for (const auto& e : raw) {
            map.edges.push_back(BspEdge{ e.v[0], e.v[1] });
        }
    }

    // 7. SurfEdges
    map.surfedges = ReadLumpArray<std::int32_t>(reader, header.lumps[LUMP_SURFEDGES], "SURFEDGES");

    // 8. Models
    {
        const auto raw = ReadLumpArray<RawModel>(reader, header.lumps[LUMP_MODELS], "MODELS");
        map.models.reserve(raw.size());
        for (const auto& m : raw) {
            map.models.push_back(BspModel{
                glm::vec3(m.mins[0], m.mins[1], m.mins[2]),
                glm::vec3(m.maxs[0], m.maxs[1], m.maxs[2]),
                glm::vec3(m.origin[0], m.origin[1], m.origin[2]),
                m.headnode,
                m.firstface,
                m.numfaces
            });
        }
    }

    return map;
}

} // namespace dequake::bsp