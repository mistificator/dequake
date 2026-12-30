#pragma once

#include "textures/Palette.hpp"

#include <deque>
#include <vector>

#include <QColor>
#include <QLineEdit>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QWidget>

namespace dequake::app {

class ColorPalettePanel final : public QWidget {
    Q_OBJECT

public:
    explicit ColorPalettePanel(QWidget* parent = nullptr);

    QColor ForegroundColor() const noexcept { return fg_color_; }
    QColor BackgroundColor() const noexcept { return bg_color_; }

    void SetForegroundColor(const QColor& color, bool add_to_recent = false);
    void SetBackgroundColor(const QColor& color);
    void SwapColors();
    void ResetColors();
    void AddRecentColor(const QColor& color);

    void SetQuake2Palette(const textures::Palette& palette);

signals:
    void foregroundColorChanged(const QColor& color);
    void backgroundColorChanged(const QColor& color);

private:
    void BuildUi();
    void SyncFromActiveColor();
    void ApplyActiveColorFromHsv(int hue, int sat, int val, int alpha, bool commit_recent);
    void ApplyRgbToSlot(bool is_foreground, const QColor& color, bool commit_recent);
    void RefreshRecentGrid();
    void RefreshQ2Grid();

    QColor fg_color_{ 255, 255, 255, 255 };
    QColor bg_color_{ 0, 0, 0, 255 };
    bool editing_bg_ = false;
    bool updating_ui_ = false;

    // Кэшированные компоненты HSV, чтобы Hue не сбрасывался в 0 на чёрном/белом
    int cached_h_ = 0;
    int cached_s_ = 0;
    int cached_v_ = 255;

    std::deque<QColor> recent_colors_;
    static constexpr std::size_t kMaxRecentColors = 16U;
    std::vector<QColor> q2_colors_;

    QWidget* fg_bg_widget_ = nullptr;
    QWidget* sv_widget_ = nullptr;
    QWidget* hue_widget_ = nullptr;
    QSlider* alpha_slider_ = nullptr;
    QSpinBox* alpha_spin_ = nullptr;
    QLineEdit* hex_edit_ = nullptr;
    QWidget* recent_grid_ = nullptr;
    QPushButton* q2_toggle_btn_ = nullptr;
    QWidget* q2_grid_ = nullptr;
};

} // namespace dequake::app