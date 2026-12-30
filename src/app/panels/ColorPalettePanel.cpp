#include "ColorPalettePanel.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

#include <QColorDialog>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QSignalBlocker>
#include <QToolTip>
#include <QVBoxLayout>

namespace dequake::app {

namespace {

void DrawMiniChecker(QPainter& p, const QRect& r, int tile = 5) {
    p.save();
    p.setClipRect(r, p.hasClipping() ? Qt::IntersectClip : Qt::ReplaceClip);
    p.fillRect(r, QColor(44, 48, 56));
    const QColor light(70, 76, 88);
    for (int y = r.top(); y <= r.bottom(); y += tile) {
        const int ry = (y - r.top()) / tile;
        for (int x = r.left(); x <= r.right(); x += tile) {
            const int rx = (x - r.left()) / tile;
            if (((rx + ry) & 1) == 0) {
                p.fillRect(QRect(x, y, tile, tile), light);
            }
        }
    }
    p.restore();
}

// Перекрывающиеся образцы FG (сверху слева) и BG (снизу справа)
class FgBgSwatchWidget final : public QWidget {
public:
    std::function<void(bool)> on_select_bg;
    std::function<void(bool)> on_open_dialog;

    explicit FgBgSwatchWidget(QWidget* parent = nullptr)
        : QWidget(parent) {
        setFixedSize(46, 40);
        setCursor(Qt::PointingHandCursor);
        setToolTip("Click FG (top-left) or BG (bottom-right) to edit; double-click for Color Dialog");
    }

    void SetState(const QColor& fg, const QColor& bg, bool editing_bg) {
        fg_ = fg;
        bg_ = bg;
        editing_bg_ = editing_bg;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, false);

        const QRect bg_r(18, 14, 24, 22);
        const QRect fg_r(4, 4, 24, 22);

        auto draw_swatch = [&](const QRect& r, const QColor& col, bool active) {
            DrawMiniChecker(p, r, 4);
            p.fillRect(r, col);
            p.setPen(QPen(active ? QColor(56, 224, 210) : QColor(148, 163, 184), active ? 2.0 : 1.0));
            p.drawRect(r);
        };

        if (editing_bg_) {
            draw_swatch(fg_r, fg_, false);
            draw_swatch(bg_r, bg_, true);
        } else {
            draw_swatch(bg_r, bg_, false);
            draw_swatch(fg_r, fg_, true);
        }
    }

    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() != Qt::LeftButton) return;
        const QRect fg_r(4, 4, 24, 22);
        const QRect bg_r(18, 14, 24, 22);
        const QPoint pt = ev->position().toPoint();
        bool pick_bg = editing_bg_;
        if (editing_bg_) {
            if (bg_r.contains(pt)) pick_bg = true;
            else if (fg_r.contains(pt)) pick_bg = false;
        } else {
            if (fg_r.contains(pt)) pick_bg = false;
            else if (bg_r.contains(pt)) pick_bg = true;
        }
        if (on_select_bg) on_select_bg(pick_bg);
        ev->accept();
    }

    void mouseDoubleClickEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton && on_open_dialog) {
            on_open_dialog(editing_bg_);
            ev->accept();
        }
    }

private:
    QColor fg_{ 255, 255, 255, 255 };
    QColor bg_{ 0, 0, 0, 255 };
    bool editing_bg_ = false;
};

// Квадрат Saturation (X) x Value (Y)
class SvSquareWidget final : public QWidget {
public:
    std::function<void(int, int, bool)> on_sv_changed;

    explicit SvSquareWidget(QWidget* parent = nullptr)
        : QWidget(parent) {
        setMinimumHeight(112);
        setMaximumHeight(132);
        setCursor(Qt::CrossCursor);
    }

    void SetHsv(int h, int s, int v) {
        const bool hue_changed = (h != h_);
        h_ = std::clamp(h, 0, 359);
        s_ = std::clamp(s, 0, 255);
        v_ = std::clamp(v, 0, 255);
        if (hue_changed) {
            cache_ = QImage();
        }
        update();
    }

protected:
    void resizeEvent(QResizeEvent* ev) override {
        cache_ = QImage();
        QWidget::resizeEvent(ev);
    }

    void paintEvent(QPaintEvent*) override {
        const int w = width();
        const int h = height();
        if (w <= 2 || h <= 2) return;

        if (cache_.size() != size()) {
            cache_ = QImage(w, h, QImage::Format_RGB32);
            for (int y = 0; y < h; ++y) {
                const int val = std::clamp(255 - (y * 255) / std::max(1, h - 1), 0, 255);
                QRgb* row = reinterpret_cast<QRgb*>(cache_.scanLine(y));
                for (int x = 0; x < w; ++x) {
                    const int sat = std::clamp((x * 255) / std::max(1, w - 1), 0, 255);
                    row[x] = QColor::fromHsv(h_, sat, val).rgb();
                }
            }
        }

        QPainter p(this);
        p.drawImage(0, 0, cache_);
        p.setPen(QColor(71, 85, 105));
        p.drawRect(0, 0, w - 1, h - 1);

        const double px = (static_cast<double>(s_) / 255.0) * static_cast<double>(w - 1);
        const double py = (1.0 - static_cast<double>(v_) / 255.0) * static_cast<double>(h - 1);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(0, 0, 0), 2.5));
        p.drawEllipse(QPointF(px, py), 5.0, 5.0);
        p.setPen(QPen(QColor(255, 255, 255), 1.3));
        p.drawEllipse(QPointF(px, py), 5.0, 5.0);
    }

    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton) {
            dragging_ = true;
            PickAt(ev->position(), false);
            ev->accept();
        }
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        if (dragging_) {
            PickAt(ev->position(), false);
            ev->accept();
        }
    }

    void mouseReleaseEvent(QMouseEvent* ev) override {
        if (dragging_ && ev->button() == Qt::LeftButton) {
            dragging_ = false;
            PickAt(ev->position(), true);
            ev->accept();
        }
    }

private:
    void PickAt(const QPointF& pos, bool commit) {
        const int w = std::max(1, width() - 1);
        const int h = std::max(1, height() - 1);
        s_ = std::clamp(static_cast<int>(std::lround((pos.x() / static_cast<double>(w)) * 255.0)), 0, 255);
        v_ = std::clamp(255 - static_cast<int>(std::lround((pos.y() / static_cast<double>(h)) * 255.0)), 0, 255);
        update();
        if (on_sv_changed) {
            on_sv_changed(s_, v_, commit);
        }
    }

    int h_ = 0;
    int s_ = 0;
    int v_ = 255;
    bool dragging_ = false;
    QImage cache_;
};

// Вертикальная полоса Hue (0..359)
class HueBarWidget final : public QWidget {
public:
    std::function<void(int, bool)> on_hue_changed;

    explicit HueBarWidget(QWidget* parent = nullptr)
        : QWidget(parent) {
        setFixedWidth(20);
        setMinimumHeight(112);
        setMaximumHeight(132);
        setCursor(Qt::SizeVerCursor);
    }

    void SetHue(int h) {
        h_ = std::clamp(h, 0, 359);
        update();
    }

protected:
    void resizeEvent(QResizeEvent* ev) override {
        cache_ = QImage();
        QWidget::resizeEvent(ev);
    }

    void paintEvent(QPaintEvent*) override {
        const int w = width();
        const int h = height();
        if (w <= 2 || h <= 2) return;

        if (cache_.size() != size()) {
            cache_ = QImage(w, h, QImage::Format_RGB32);
            for (int y = 0; y < h; ++y) {
                const int hue = std::clamp((y * 359) / std::max(1, h - 1), 0, 359);
                const QRgb rgb = QColor::fromHsv(hue, 255, 255).rgb();
                QRgb* row = reinterpret_cast<QRgb*>(cache_.scanLine(y));
                std::fill(row, row + w, rgb);
            }
        }

        QPainter p(this);
        p.drawImage(0, 0, cache_);
        p.setPen(QColor(71, 85, 105));
        p.drawRect(0, 0, w - 1, h - 1);

        const int py = static_cast<int>(std::lround((static_cast<double>(h_) / 359.0) * static_cast<double>(h - 1)));
        p.setPen(QPen(QColor(0, 0, 0), 3.0));
        p.drawLine(1, py, w - 2, py);
        p.setPen(QPen(QColor(255, 255, 255), 1.4));
        p.drawLine(1, py, w - 2, py);
    }

    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() == Qt::LeftButton) {
            dragging_ = true;
            PickAt(ev->position(), false);
            ev->accept();
        }
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        if (dragging_) {
            PickAt(ev->position(), false);
            ev->accept();
        }
    }

    void mouseReleaseEvent(QMouseEvent* ev) override {
        if (dragging_ && ev->button() == Qt::LeftButton) {
            dragging_ = false;
            PickAt(ev->position(), true);
            ev->accept();
        }
    }

private:
    void PickAt(const QPointF& pos, bool commit) {
        const int h = std::max(1, height() - 1);
        h_ = std::clamp(static_cast<int>(std::lround((pos.y() / static_cast<double>(h)) * 359.0)), 0, 359);
        update();
        if (on_hue_changed) {
            on_hue_changed(h_, commit);
        }
    }

    int h_ = 0;
    bool dragging_ = false;
    QImage cache_;
};

// Универсальная сетка свотчей (для Recent Colors и палитры Quake II 16x16)
class SwatchGridWidget final : public QWidget {
public:
    std::function<void(int, const QColor&, bool)> on_swatch_clicked; // index, color, right_button

    SwatchGridWidget(int cols, int rows, int cell_h, bool is_q2_palette, QWidget* parent = nullptr)
        : QWidget(parent),
        cols_(std::max(1, cols)),
        rows_(std::max(1, rows)),
        is_q2_palette_(is_q2_palette) {
        setMouseTracking(true);
        setCursor(Qt::PointingHandCursor);
        setFixedHeight(rows_ * cell_h + 2);
    }

    void SetColors(std::vector<QColor> colors) {
        colors_ = std::move(colors);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(20, 24, 32));

        const double cw = static_cast<double>(std::max(1, width() - 2)) / static_cast<double>(cols_);
        const double ch = static_cast<double>(std::max(1, height() - 2)) / static_cast<double>(rows_);

        for (int idx = 0; idx < static_cast<int>(colors_.size()) && idx < cols_ * rows_; ++idx) {
            const int r = idx / cols_;
            const int c = idx % cols_;
            const QRect cell(
                1 + static_cast<int>(std::floor(c * cw)),
                1 + static_cast<int>(std::floor(r * ch)),
                std::max(2, static_cast<int>(std::ceil(cw)) - (is_q2_palette_ ? 0 : 1)),
                std::max(2, static_cast<int>(std::ceil(ch)) - (is_q2_palette_ ? 0 : 1)));

            if (colors_[static_cast<std::size_t>(idx)].alpha() < 255) {
                DrawMiniChecker(p, cell, 3);
            }
            p.fillRect(cell, colors_[static_cast<std::size_t>(idx)]);

            if (idx == hover_idx_) {
                p.setPen(QColor(255, 255, 255));
                p.drawRect(cell.adjusted(0, 0, -1, -1));
            }
        }

        p.setPen(QColor(71, 85, 105));
        p.drawRect(0, 0, width() - 1, height() - 1);
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        const int idx = IndexAt(ev->position());
        if (idx != hover_idx_) {
            hover_idx_ = idx;
            update();
        }
        if (idx >= 0 && idx < static_cast<int>(colors_.size())) {
            const QColor& c = colors_[static_cast<std::size_t>(idx)];
            const QString tip = is_q2_palette_
                                    ? QString("Q2 #%1  RGB(%2,%3,%4)  %5\nLMB: Foreground | RMB: Background")
                                          .arg(idx).arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.name().toUpper())
                                    : QString("RGBA(%1,%2,%3,%4)  %5\nLMB: Foreground | RMB: Background")
                                          .arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha())
                                          .arg(c.name(QColor::HexArgb).toUpper());
            QToolTip::showText(ev->globalPosition().toPoint(), tip, this);
        }
    }

    void leaveEvent(QEvent* ev) override {
        hover_idx_ = -1;
        update();
        QWidget::leaveEvent(ev);
    }

    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() != Qt::LeftButton && ev->button() != Qt::RightButton) return;
        const int idx = IndexAt(ev->position());
        if (idx >= 0 && idx < static_cast<int>(colors_.size()) && on_swatch_clicked) {
            on_swatch_clicked(idx, colors_[static_cast<std::size_t>(idx)], ev->button() == Qt::RightButton);
            ev->accept();
        }
    }

private:
    int IndexAt(const QPointF& pos) const noexcept {
        const double cw = static_cast<double>(std::max(1, width() - 2)) / static_cast<double>(cols_);
        const double ch = static_cast<double>(std::max(1, height() - 2)) / static_cast<double>(rows_);
        const int c = static_cast<int>(std::floor((pos.x() - 1.0) / cw));
        const int r = static_cast<int>(std::floor((pos.y() - 1.0) / ch));
        if (c < 0 || c >= cols_ || r < 0 || r >= rows_) {
            return -1;
        }
        return r * cols_ + c;
    }

    int cols_ = 16;
    int rows_ = 1;
    bool is_q2_palette_ = false;
    int hover_idx_ = -1;
    std::vector<QColor> colors_;
};

} // namespace

ColorPalettePanel::ColorPalettePanel(QWidget* parent)
    : QWidget(parent) {
    recent_colors_ = {
        QColor(255, 255, 255, 255),
        QColor(0, 0, 0, 255),
        QColor(180, 180, 180, 255),
        QColor(96, 96, 96, 255),
        QColor(184, 92, 46, 255),
        QColor(124, 72, 42, 255),
        QColor(214, 168, 72, 255),
        QColor(92, 128, 84, 255),
        QColor(68, 118, 148, 255),
        QColor(176, 52, 44, 255)
    };

    BuildUi();
    SetQuake2Palette(textures::Palette{});
    SyncFromActiveColor();
    RefreshRecentGrid();
}

void ColorPalettePanel::BuildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(6);

    // 1. Верхняя строка: FG/BG + HEX + Swap/Reset/Dialog
    auto* top_row = new QHBoxLayout();
    top_row->setSpacing(6);

    auto* fg_bg = new FgBgSwatchWidget(this);
    fg_bg_widget_ = fg_bg;
    fg_bg->on_select_bg = [this](bool edit_bg) {
        editing_bg_ = edit_bg;
        SyncFromActiveColor();
    };
    fg_bg->on_open_dialog = [this](bool edit_bg) {
        const QColor init = edit_bg ? bg_color_ : fg_color_;
        const QColor picked = QColorDialog::getColor(
            init, this, edit_bg ? "Background Color" : "Foreground Color", QColorDialog::ShowAlphaChannel);
        if (picked.isValid()) {
            ApplyRgbToSlot(!edit_bg, picked, true);
        }
    };
    top_row->addWidget(fg_bg);

    auto* hex_col = new QVBoxLayout();
    hex_col->setSpacing(3);

    auto* hex_row = new QHBoxLayout();
    hex_row->setSpacing(4);
    hex_edit_ = new QLineEdit(this);
    hex_edit_->setPlaceholderText("#RRGGBB");
    hex_edit_->setMaxLength(9);
    hex_row->addWidget(hex_edit_, 1);

    auto* dlg_btn = new QPushButton("...", this);
    dlg_btn->setMinimumWidth(34);
    dlg_btn->setMaximumWidth(38);
    dlg_btn->setToolTip("Open system color picker");
    hex_row->addWidget(dlg_btn);
    hex_col->addLayout(hex_row);

    auto* act_row = new QHBoxLayout();
    act_row->setSpacing(4);
    auto* swap_btn = new QPushButton("Swap (X)", this);
    auto* reset_btn = new QPushButton("B/W (D)", this);
    act_row->addWidget(swap_btn, 1);
    act_row->addWidget(reset_btn, 1);
    hex_col->addLayout(act_row);

    top_row->addLayout(hex_col, 1);
    root->addLayout(top_row);

    // 2. HSV квадрат + полоса Hue
    auto* hsv_row = new QHBoxLayout();
    hsv_row->setSpacing(6);

    auto* sv = new SvSquareWidget(this);
    sv_widget_ = sv;
    sv->on_sv_changed = [this](int s, int v, bool commit) {
        ApplyActiveColorFromHsv(cached_h_, s, v, alpha_spin_->value(), commit);
    };
    hsv_row->addWidget(sv, 1);

    auto* hue = new HueBarWidget(this);
    hue_widget_ = hue;
    hue->on_hue_changed = [this](int h, bool commit) {
        ApplyActiveColorFromHsv(h, cached_s_, cached_v_, alpha_spin_->value(), commit);
    };
    hsv_row->addWidget(hue);
    root->addLayout(hsv_row);

    // 3. Полоса Alpha
    auto* alpha_row = new QHBoxLayout();
    alpha_row->setSpacing(4);
    alpha_row->addWidget(new QLabel("Alpha:", this));
    alpha_slider_ = new QSlider(Qt::Horizontal, this);
    alpha_slider_->setRange(0, 255);
    alpha_slider_->setValue(255);
    alpha_spin_ = new QSpinBox(this);
    alpha_spin_->setRange(0, 255);
    alpha_spin_->setValue(255);
    alpha_spin_->setMinimumWidth(92);
    alpha_row->addWidget(alpha_slider_, 1);
    alpha_row->addWidget(alpha_spin_);
    root->addLayout(alpha_row);

    // 4. Recent Colors (16 слотов)
    auto* rec_lbl = new QLabel("Recent (LMB: FG, RMB: BG):", this);
    rec_lbl->setStyleSheet("color: #94a3b8; font-size: 11px;");
    root->addWidget(rec_lbl);

    auto* recent = new SwatchGridWidget(16, 1, 18, false, this);
    recent_grid_ = recent;
    recent->on_swatch_clicked = [this](int, const QColor& col, bool rmb) {
        ApplyRgbToSlot(!rmb, col, false);
    };
    root->addWidget(recent);

    // 5. Сворачиваемая палитра Quake II (256 цветов, 16x16)
    q2_toggle_btn_ = new QPushButton("Quake II Palette (256)  [+]", this);
    q2_toggle_btn_->setCheckable(true);
    q2_toggle_btn_->setChecked(false);
    q2_toggle_btn_->setStyleSheet("QPushButton { text-align: left; padding: 3px 6px; }");
    root->addWidget(q2_toggle_btn_);

    auto* q2_grid = new SwatchGridWidget(16, 16, 11, true, this);
    q2_grid_ = q2_grid;
    q2_grid_->setVisible(false);
    q2_grid->on_swatch_clicked = [this](int, const QColor& col, bool rmb) {
        QColor chosen = col;
        chosen.setAlpha(255);
        ApplyRgbToSlot(!rmb, chosen, true);
    };
    root->addWidget(q2_grid);

    // Сигналы контролов
    connect(swap_btn, &QPushButton::clicked, this, &ColorPalettePanel::SwapColors);
    connect(reset_btn, &QPushButton::clicked, this, &ColorPalettePanel::ResetColors);
    connect(dlg_btn, &QPushButton::clicked, this, [this]() {
        const QColor init = editing_bg_ ? bg_color_ : fg_color_;
        const QColor picked = QColorDialog::getColor(
            init, this, editing_bg_ ? "Background Color" : "Foreground Color", QColorDialog::ShowAlphaChannel);
        if (picked.isValid()) {
            ApplyRgbToSlot(!editing_bg_, picked, true);
        }
    });

    connect(alpha_slider_, &QSlider::valueChanged, this, [this](int v) {
        if (updating_ui_) return;
        QSignalBlocker b(alpha_spin_);
        alpha_spin_->setValue(v);
        ApplyActiveColorFromHsv(cached_h_, cached_s_, cached_v_, v, false);
    });
    connect(alpha_slider_, &QSlider::sliderReleased, this, [this]() {
        AddRecentColor(editing_bg_ ? bg_color_ : fg_color_);
    });
    connect(alpha_spin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
        if (updating_ui_) return;
        QSignalBlocker b(alpha_slider_);
        alpha_slider_->setValue(v);
        ApplyActiveColorFromHsv(cached_h_, cached_s_, cached_v_, v, true);
    });

    connect(hex_edit_, &QLineEdit::editingFinished, this, [this]() {
        if (updating_ui_) return;
        QString txt = hex_edit_->text().trimmed();
        if (!txt.startsWith('#')) {
            txt.prepend('#');
        }
        QColor parsed(txt);
        if (parsed.isValid()) {
            if (txt.size() == 7) {
                parsed.setAlpha(editing_bg_ ? bg_color_.alpha() : fg_color_.alpha());
            }
            ApplyRgbToSlot(!editing_bg_, parsed, true);
        } else {
            SyncFromActiveColor();
        }
    });

    connect(q2_toggle_btn_, &QPushButton::toggled, this, [this](bool expanded) {
        q2_grid_->setVisible(expanded);
        q2_toggle_btn_->setText(
            expanded ? "Quake II Palette (256)  [-]" : "Quake II Palette (256)  [+]");
    });
}

void ColorPalettePanel::SetForegroundColor(const QColor& color, bool add_to_recent) {
    if (!color.isValid()) return;
    fg_color_ = color;
    if (add_to_recent) {
        AddRecentColor(color);
    }
    if (!editing_bg_) {
        SyncFromActiveColor();
    } else if (auto* w = static_cast<FgBgSwatchWidget*>(fg_bg_widget_)) {
        w->SetState(fg_color_, bg_color_, editing_bg_);
    }
}

void ColorPalettePanel::SetBackgroundColor(const QColor& color) {
    if (!color.isValid()) return;
    bg_color_ = color;
    if (editing_bg_) {
        SyncFromActiveColor();
    } else if (auto* w = static_cast<FgBgSwatchWidget*>(fg_bg_widget_)) {
        w->SetState(fg_color_, bg_color_, editing_bg_);
    }
}

void ColorPalettePanel::SwapColors() {
    std::swap(fg_color_, bg_color_);
    SyncFromActiveColor();
    emit foregroundColorChanged(fg_color_);
    emit backgroundColorChanged(bg_color_);
}

void ColorPalettePanel::ResetColors() {
    fg_color_ = QColor(255, 255, 255, 255);
    bg_color_ = QColor(0, 0, 0, 255);
    editing_bg_ = false;
    SyncFromActiveColor();
    emit foregroundColorChanged(fg_color_);
    emit backgroundColorChanged(bg_color_);
}

void ColorPalettePanel::AddRecentColor(const QColor& color) {
    if (!color.isValid()) return;
    for (auto it = recent_colors_.begin(); it != recent_colors_.end(); ++it) {
        if (*it == color) {
            recent_colors_.erase(it);
            break;
        }
    }
    recent_colors_.push_front(color);
    while (recent_colors_.size() > kMaxRecentColors) {
        recent_colors_.pop_back();
    }
    RefreshRecentGrid();
}

void ColorPalettePanel::SetQuake2Palette(const textures::Palette& palette) {
    q2_colors_.resize(256U);
    for (std::size_t i = 0; i < 256U; ++i) {
        const auto& rgb = palette.Color(static_cast<std::uint8_t>(i));
        q2_colors_[i] = QColor(rgb.r, rgb.g, rgb.b, 255);
    }
    RefreshQ2Grid();
}

void ColorPalettePanel::SyncFromActiveColor() {
    updating_ui_ = true;
    const QColor& active = editing_bg_ ? bg_color_ : fg_color_;

    int h = 0;
    int s = 0;
    int v = 0;
    active.getHsv(&h, &s, &v);
    if (h >= 0) {
        cached_h_ = h;
    }
    cached_s_ = std::clamp(s, 0, 255);
    cached_v_ = std::clamp(v, 0, 255);

    if (auto* w = static_cast<FgBgSwatchWidget*>(fg_bg_widget_)) {
        w->SetState(fg_color_, bg_color_, editing_bg_);
    }
    if (auto* sv = static_cast<SvSquareWidget*>(sv_widget_)) {
        sv->SetHsv(cached_h_, cached_s_, cached_v_);
    }
    if (auto* hue = static_cast<HueBarWidget*>(hue_widget_)) {
        hue->SetHue(cached_h_);
    }
    alpha_slider_->setValue(active.alpha());
    alpha_spin_->setValue(active.alpha());
    hex_edit_->setText(
        active.alpha() == 255
            ? active.name(QColor::HexRgb).toUpper()
            : active.name(QColor::HexArgb).toUpper());
    updating_ui_ = false;
}

void ColorPalettePanel::ApplyActiveColorFromHsv(
    int hue,
    int sat,
    int val,
    int alpha,
    bool commit_recent) {
    cached_h_ = std::clamp(hue, 0, 359);
    cached_s_ = std::clamp(sat, 0, 255);
    cached_v_ = std::clamp(val, 0, 255);

    QColor col = QColor::fromHsv(cached_h_, cached_s_, cached_v_, std::clamp(alpha, 0, 255));
    if (editing_bg_) {
        bg_color_ = col;
    } else {
        fg_color_ = col;
    }

    updating_ui_ = true;
    if (auto* w = static_cast<FgBgSwatchWidget*>(fg_bg_widget_)) {
        w->SetState(fg_color_, bg_color_, editing_bg_);
    }
    if (auto* sv = static_cast<SvSquareWidget*>(sv_widget_)) {
        sv->SetHsv(cached_h_, cached_s_, cached_v_);
    }
    if (auto* hue_w = static_cast<HueBarWidget*>(hue_widget_)) {
        hue_w->SetHue(cached_h_);
    }
    alpha_slider_->setValue(col.alpha());
    alpha_spin_->setValue(col.alpha());
    hex_edit_->setText(
        col.alpha() == 255
            ? col.name(QColor::HexRgb).toUpper()
            : col.name(QColor::HexArgb).toUpper());
    updating_ui_ = false;

    if (commit_recent) {
        AddRecentColor(col);
    }

    if (editing_bg_) {
        emit backgroundColorChanged(bg_color_);
    } else {
        emit foregroundColorChanged(fg_color_);
    }
}

void ColorPalettePanel::ApplyRgbToSlot(bool is_foreground, const QColor& color, bool commit_recent) {
    if (!color.isValid()) return;
    if (is_foreground) {
        fg_color_ = color;
    } else {
        bg_color_ = color;
    }
    if (commit_recent) {
        AddRecentColor(color);
    }
    SyncFromActiveColor();
    if (is_foreground) {
        emit foregroundColorChanged(fg_color_);
    } else {
        emit backgroundColorChanged(bg_color_);
    }
}

void ColorPalettePanel::RefreshRecentGrid() {
    if (auto* g = static_cast<SwatchGridWidget*>(recent_grid_)) {
        g->SetColors(std::vector<QColor>(recent_colors_.begin(), recent_colors_.end()));
    }
}

void ColorPalettePanel::RefreshQ2Grid() {
    if (auto* g = static_cast<SwatchGridWidget*>(q2_grid_)) {
        g->SetColors(q2_colors_);
    }
}

} // namespace dequake::app
