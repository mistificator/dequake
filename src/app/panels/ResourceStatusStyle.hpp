#pragma once

#include "textures/LiveTextureOverlay.hpp"
#include "util/StringUtil.hpp"
#include "vfs/VirtualFileSystem.hpp"

#include <algorithm>
#include <cstdint>
#include <string_view>

#include <QColor>
#include <QIcon>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QString>

namespace dequake::app {

// Единый статус модификации ресурса во всех панелях Dequake Studio:
// Original    — стоковый файл из базовых архивов
// ModOverride — переопределён / сохранён в рабочем слое мода (workspace)
// LiveUnsaved — несохранённая живая правка текстуры в памяти (Texture Studio)
enum class ResourceModState : std::uint8_t {
    Original = 0,
    ModOverride = 1,
    LiveUnsaved = 2
};

namespace ResourceStatusStyle {

inline ResourceModState Combine(ResourceModState a, ResourceModState b) noexcept {
    return (static_cast<std::uint8_t>(a) >= static_cast<std::uint8_t>(b)) ? a : b;
}

inline QColor DotColor(ResourceModState state) noexcept {
    switch (state) {
    case ResourceModState::LiveUnsaved: return QColor("#22c55e");
    case ResourceModState::ModOverride: return QColor("#f59e0b");
    case ResourceModState::Original:
    default:                            return QColor();
    }
}

inline QColor TextColor(ResourceModState state) noexcept {
    switch (state) {
    case ResourceModState::LiveUnsaved: return QColor("#4ade80");
    case ResourceModState::ModOverride: return QColor("#fbbf24");
    case ResourceModState::Original:
    default:                            return QColor();
    }
}

inline const char* ShortTag(ResourceModState state) noexcept {
    switch (state) {
    case ResourceModState::LiveUnsaved: return "LIVE";
    case ResourceModState::ModOverride: return "MOD";
    case ResourceModState::Original:
    default:                            return "";
    }
}

inline QString BracketTag(ResourceModState state) {
    switch (state) {
    case ResourceModState::LiveUnsaved: return QStringLiteral("[LIVE]");
    case ResourceModState::ModOverride: return QStringLiteral("[MOD]");
    case ResourceModState::Original:
    default:                            return {};
    }
}

inline QString TooltipNote(ResourceModState state) {
    switch (state) {
    case ResourceModState::LiveUnsaved: return QStringLiteral("Unsaved Live Edit (Texture Studio)");
    case ResourceModState::ModOverride: return QStringLiteral("Modified in Mod (workspace)");
    case ResourceModState::Original:
    default:                            return {};
    }
}

inline QString HtmlBadge(ResourceModState state) {
    switch (state) {
    case ResourceModState::LiveUnsaved:
        return QString::fromUtf8("<span style='color:#4ade80; white-space:nowrap;'><b>\u25CF [LIVE]</b></span>");
    case ResourceModState::ModOverride:
        return QString::fromUtf8("<span style='color:#fbbf24; white-space:nowrap;'><b>\u25CF [MOD]</b></span>");
    case ResourceModState::Original:
    default:
        return {};
    }
}

// Рисует цветную точку ● с контрастным тёмным контуром поверх правого нижнего угла иконки файла/папки
inline QIcon DecorateIcon(const QIcon& base_icon, ResourceModState state, int size_px = 16) {
    if (state == ResourceModState::Original) {
        return base_icon;
    }
    const QColor dot = DotColor(state);
    if (!dot.isValid()) {
        return base_icon;
    }

    QPixmap pm(size_px, size_px);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    base_icon.paint(&p, 0, 0, size_px, size_px);

    const qreal r = std::max<qreal>(3.2, static_cast<qreal>(size_px) * 0.23);
    const QPointF center(static_cast<qreal>(size_px) - r - 0.8,
                         static_cast<qreal>(size_px) - r - 0.8);
    p.setPen(QPen(QColor("#0f172a"), 1.3));
    p.setBrush(dot);
    p.drawEllipse(center, r, r);
    p.end();

    return QIcon(pm);
}

// Рисует самостоятельную круглую точку ● для списков Skin:, кнопок Tex... и таблицы Materials
inline QIcon DotIcon(ResourceModState state, int size_px = 12) {
    if (state == ResourceModState::Original) {
        return QIcon();
    }
    const QColor dot = DotColor(state);
    if (!dot.isValid()) {
        return QIcon();
    }

    QPixmap pm(size_px, size_px);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    const qreal r = static_cast<qreal>(size_px) * 0.36;
    const QPointF center(static_cast<qreal>(size_px) * 0.5, static_cast<qreal>(size_px) * 0.5);
    p.setPen(QPen(QColor("#0f172a"), 1.1));
    p.setBrush(dot);
    p.drawEllipse(center, r, r);
    p.end();

    return QIcon(pm);
}

inline bool IsWorkspaceSourceId(std::string_view source_id) noexcept {
    return util::EqualsIgnoreCase(source_id, "workspace") ||
           util::EqualsIgnoreCase(source_id, "workspace:dir");
}

inline ResourceModState DetectVfsState(
    const vfs::VirtualFileSystem* vfs,
    std::string_view vpath,
    std::string_view source_id = {},
    bool check_live_texture = false) {
    if (check_live_texture && !vpath.empty() &&
        textures::LiveTextureOverlay::Global().Contains(vpath)) {
        return ResourceModState::LiveUnsaved;
    }
    if (IsWorkspaceSourceId(source_id)) {
        return ResourceModState::ModOverride;
    }
    if (vfs && !vpath.empty() && vfs->IsWorkspaceOverride(vpath)) {
        return ResourceModState::ModOverride;
    }
    return ResourceModState::Original;
}

} // namespace ResourceStatusStyle

} // namespace dequake::app
