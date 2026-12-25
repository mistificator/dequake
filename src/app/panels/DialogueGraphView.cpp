#include "DialogueGraphView.hpp"
#include "util/StringUtil.hpp"

#include <algorithm>
#include <cmath>
#include <queue>
#include <unordered_set>

#include <QBrush>
#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QGraphicsItem>
#include <QGraphicsPathItem>
#include <QGraphicsSceneMouseEvent>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QVBoxLayout>
#include <QWheelEvent>

namespace dequake::app {

namespace {

constexpr qreal kCardWidth = 232.0;
constexpr qreal kHeaderHeight = 26.0;
constexpr qreal kTextAreaHeight = 46.0;
constexpr qreal kChoiceRowHeight = 19.0;
constexpr qreal kBottomPad = 8.0;
constexpr qreal kGridStep = 24.0;

bool IsExitNext(std::string_view next_id) noexcept {
    const std::string low = util::ToLowerTrimmed(next_id);
    return low.empty() || low == "exit" || low == "close" || low == "end";
}

class BlueprintGraphicsView final : public QGraphicsView {
public:
    explicit BlueprintGraphicsView(QGraphicsScene* scene, QWidget* parent = nullptr)
        : QGraphicsView(scene, parent) {
        setRenderHint(QPainter::Antialiasing, true);
        setRenderHint(QPainter::TextAntialiasing, true);
        setDragMode(QGraphicsView::ScrollHandDrag);
        setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
        setResizeAnchor(QGraphicsView::AnchorViewCenter);
        setViewportUpdateMode(QGraphicsView::SmartViewportUpdate);
        setFrameShape(QFrame::StyledPanel);
    }

protected:
    void wheelEvent(QWheelEvent* event) override {
        const double factor = (event->angleDelta().y() > 0) ? 1.15 : (1.0 / 1.15);
        const double cur_scale = transform().m11();
        if ((factor > 1.0 && cur_scale < 2.5) || (factor < 1.0 && cur_scale > 0.25)) {
            scale(factor, factor);
        }
        event->accept();
    }

    void drawBackground(QPainter* painter, const QRectF& rect) override {
        painter->fillRect(rect, QColor("#11151d"));

        const qreal left = std::floor(rect.left() / kGridStep) * kGridStep;
        const qreal top = std::floor(rect.top() / kGridStep) * kGridStep;

        painter->setPen(QPen(QColor("#1b2230"), 1.0));
        for (qreal x = left; x < rect.right(); x += kGridStep) {
            painter->drawLine(QPointF(x, rect.top()), QPointF(x, rect.bottom()));
        }
        for (qreal y = top; y < rect.bottom(); y += kGridStep) {
            painter->drawLine(QPointF(rect.left(), y), QPointF(rect.right(), y));
        }

        const qreal major = kGridStep * 4.0;
        const qreal mleft = std::floor(rect.left() / major) * major;
        const qreal mtop = std::floor(rect.top() / major) * major;
        painter->setPen(QPen(QColor("#242d3f"), 1.0));
        for (qreal x = mleft; x < rect.right(); x += major) {
            painter->drawLine(QPointF(x, rect.top()), QPointF(x, rect.bottom()));
        }
        for (qreal y = mtop; y < rect.bottom(); y += major) {
            painter->drawLine(QPointF(rect.left(), y), QPointF(rect.right(), y));
        }
    }
};

} // namespace

class DialogueGraphNodeItem final : public QGraphicsItem {
public:
    DialogueGraphNodeItem(
        DialogueGraphView* owner,
        const rpg::DialogueNode& node,
        const std::string& default_speaker,
        bool is_start,
        bool is_reachable)
        : owner_(owner)
        , node_id_(node.id)
        , is_start_(is_start)
        , is_reachable_(is_reachable)
        , has_sound_(!node.sound.empty())
        , has_portrait_(!node.portrait.empty())
        , on_enter_count_(static_cast<int>(node.on_enter.size())) {
        speaker_ = QString::fromStdString(node.speaker.empty() ? default_speaker : node.speaker);
        text_preview_ = QString::fromStdString(node.text).simplified();

        choices_.reserve(node.choices.size());
        for (const auto& ch : node.choices) {
            ChoiceVisual cv;
            cv.text = QString::fromStdString(ch.text);
            cv.next = ch.next;
            cv.has_condition = !ch.condition.empty();
            cv.is_exit = IsExitNext(ch.next);
            choices_.push_back(std::move(cv));
        }

        const int rows = std::max(1, static_cast<int>(choices_.size()));
        height_ = kHeaderHeight + kTextAreaHeight + rows * kChoiceRowHeight + kBottomPad;

        setFlags(QGraphicsItem::ItemIsMovable |
                 QGraphicsItem::ItemIsSelectable |
                 QGraphicsItem::ItemSendsGeometryChanges);
        setZValue(2.0);
        setCursor(Qt::OpenHandCursor);
    }

    const std::string& NodeId() const noexcept { return node_id_; }

    QPointF InputPortScenePos() const {
        return mapToScene(QPointF(0.0, kHeaderHeight * 0.5));
    }

    QPointF ChoiceOutputPortScenePos(int choice_index) const {
        const int clamped = std::clamp(choice_index, 0, std::max(0, static_cast<int>(choices_.size()) - 1));
        const qreal y = kHeaderHeight + kTextAreaHeight + (clamped + 0.5) * kChoiceRowHeight;
        return mapToScene(QPointF(kCardWidth, y));
    }

    QPointF BottomCenterScenePos() const {
        return mapToScene(QPointF(kCardWidth * 0.5, height_));
    }

    QRectF boundingRect() const override {
        return QRectF(-4.0, -4.0, kCardWidth + 8.0, height_ + 8.0);
    }

    void paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*) override {
        const QRectF card(0.0, 0.0, kCardWidth, height_);

        // Тень и корпус карточки
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(0, 0, 0, 90));
        painter->drawRoundedRect(card.translated(3.0, 3.0), 7.0, 7.0);

        const bool sel = isSelected();
        QColor border = sel ? QColor("#60a5fa") : (is_start_ ? QColor("#22c55e") : (is_reachable_ ? QColor("#334155") : QColor("#ef4444")));
        painter->setPen(QPen(border, sel ? 2.4 : 1.4));
        painter->setBrush(QColor("#1e2430"));
        painter->drawRoundedRect(card, 7.0, 7.0);

        // Шапка
        QColor header_bg = is_start_ ? QColor("#14532d") : (is_reachable_ ? QColor("#263042") : QColor("#451a1a"));
        QPainterPath header_path;
        header_path.addRoundedRect(QRectF(0.0, 0.0, kCardWidth, kHeaderHeight), 7.0, 7.0);
        header_path.addRect(QRectF(0.0, kHeaderHeight - 7.0, kCardWidth, 7.0));
        painter->setPen(Qt::NoPen);
        painter->setBrush(header_bg);
        painter->drawPath(header_path.simplified());

        // Заголовок: ID узла + бейджи
        QFont title_font("Segoe UI", 9, QFont::Bold);
        painter->setFont(title_font);
        painter->setPen(QColor("#f8fafc"));
        const QString id_str = QString::fromStdString(node_id_);
        painter->drawText(QRectF(10.0, 3.0, kCardWidth - 88.0, kHeaderHeight - 4.0),
                          Qt::AlignVCenter | Qt::AlignLeft,
                          QFontMetrics(title_font).elidedText(id_str, Qt::ElideRight, static_cast<int>(kCardWidth - 90.0)));

        QString badges;
        if (is_start_) badges += "START ";
        if (has_sound_) badges += "SND ";
        if (has_portrait_) badges += "PIC ";
        if (on_enter_count_ > 0) badges += QString("A%1").arg(on_enter_count_);

        QFont badge_font("Consolas", 7, QFont::Bold);
        painter->setFont(badge_font);
        painter->setPen(QColor("#93c5fd"));
        painter->drawText(QRectF(kCardWidth - 84.0, 3.0, 76.0, kHeaderHeight - 4.0),
                          Qt::AlignVCenter | Qt::AlignRight, badges.trimmed());

        // Имя спикера и текст узла
        QFont sp_font("Segoe UI", 8, QFont::DemiBold);
        painter->setFont(sp_font);
        painter->setPen(QColor("#6ee787"));
        painter->drawText(QRectF(10.0, kHeaderHeight + 2.0, kCardWidth - 20.0, 14.0),
                          Qt::AlignVCenter | Qt::AlignLeft,
                          QFontMetrics(sp_font).elidedText(speaker_, Qt::ElideRight, static_cast<int>(kCardWidth - 20.0)));

        QFont body_font("Segoe UI", 8);
        painter->setFont(body_font);
        painter->setPen(QColor("#cbd5e1"));
        painter->drawText(QRectF(10.0, kHeaderHeight + 16.0, kCardWidth - 20.0, kTextAreaHeight - 18.0),
                          Qt::AlignTop | Qt::AlignLeft | Qt::TextWordWrap,
                          text_preview_.left(110));

        // Разделитель перед вариантами ответа
        const qreal ch_top = kHeaderHeight + kTextAreaHeight;
        painter->setPen(QPen(QColor("#334155"), 1.0));
        painter->drawLine(QPointF(6.0, ch_top - 2.0), QPointF(kCardWidth - 6.0, ch_top - 2.0));

        // Входной порт слева в шапке
        painter->setPen(QPen(QColor("#0f172a"), 1.0));
        painter->setBrush(QColor("#94a3b8"));
        painter->drawEllipse(QPointF(0.0, kHeaderHeight * 0.5), 4.0, 4.0);

        // Строки вариантов ответа + выходные порты
        QFont ch_font("Segoe UI", 8);
        painter->setFont(ch_font);
        QFontMetrics ch_fm(ch_font);

        if (choices_.empty()) {
            painter->setPen(QColor("#64748b"));
            painter->drawText(QRectF(10.0, ch_top, kCardWidth - 20.0, kChoiceRowHeight),
                              Qt::AlignVCenter | Qt::AlignLeft, "(no choices -> exit)");
        } else {
            for (int i = 0; i < static_cast<int>(choices_.size()); ++i) {
                const auto& ch = choices_[static_cast<std::size_t>(i)];
                const qreal ry = ch_top + i * kChoiceRowHeight;
                const QString prefix = QString("%1.%2 ").arg(i + 1).arg(ch.has_condition ? "?" : "");
                const QString label = ch_fm.elidedText(
                    prefix + ch.text, Qt::ElideRight, static_cast<int>(kCardWidth - (ch.is_exit ? 54.0 : 26.0)));

                painter->setPen(ch.has_condition ? QColor("#fde68a") : QColor("#e2e8f0"));
                painter->drawText(QRectF(10.0, ry, kCardWidth - 24.0, kChoiceRowHeight),
                                  Qt::AlignVCenter | Qt::AlignLeft, label);

                if (ch.is_exit) {
                    painter->setPen(QColor("#4ade80"));
                    painter->drawText(QRectF(kCardWidth - 44.0, ry, 36.0, kChoiceRowHeight),
                                      Qt::AlignVCenter | Qt::AlignRight, "[END]");
                } else {
                    painter->setPen(QPen(QColor("#0f172a"), 1.0));
                    painter->setBrush(ch.has_condition ? QColor("#fbbf24") : QColor("#38bdf8"));
                    painter->drawEllipse(QPointF(kCardWidth, ry + kChoiceRowHeight * 0.5), 4.0, 4.0);
                }
            }
        }
    }

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override {
        if (change == ItemPositionHasChanged && owner_ && !owner_->rebuilding_) {
            const QPointF p = value.toPointF();
            owner_->NotifyNodeMoved(node_id_, static_cast<float>(p.x()), static_cast<float>(p.y()));
        }
        return QGraphicsItem::itemChange(change, value);
    }

    void mousePressEvent(QGraphicsSceneMouseEvent* event) override {
        setCursor(Qt::ClosedHandCursor);
        QGraphicsItem::mousePressEvent(event);
        if (owner_) {
            owner_->NotifyNodeSelected(node_id_);
        }
    }

    void mouseReleaseEvent(QGraphicsSceneMouseEvent* event) override {
        setCursor(Qt::OpenHandCursor);
        QGraphicsItem::mouseReleaseEvent(event);
    }

    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) override {
        QGraphicsItem::mouseDoubleClickEvent(event);
        if (owner_) {
            owner_->NotifyNodeDoubleClicked(node_id_);
        }
    }

private:
    struct ChoiceVisual {
        QString text;
        std::string next;
        bool has_condition = false;
        bool is_exit = false;
    };

    DialogueGraphView* owner_ = nullptr;
    std::string node_id_;
    QString speaker_;
    QString text_preview_;
    bool is_start_ = false;
    bool is_reachable_ = true;
    bool has_sound_ = false;
    bool has_portrait_ = false;
    int on_enter_count_ = 0;
    std::vector<ChoiceVisual> choices_;
    qreal height_ = 110.0;
};

DialogueGraphView::DialogueGraphView(QWidget* parent)
    : QWidget(parent) {
    BuildUi();
}

void DialogueGraphView::BuildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    auto* bar = new QHBoxLayout();
    bar->setContentsMargins(2, 2, 2, 2);

    auto_layout_btn_ = new QPushButton("Auto Layout", this);
    fit_btn_ = new QPushButton("Fit All", this);
    zoom_in_btn_ = new QPushButton("+", this);
    zoom_in_btn_->setFixedWidth(26);
    zoom_out_btn_ = new QPushButton("-", this);
    zoom_out_btn_->setFixedWidth(26);
    info_label_ = new QLabel("Drag nodes to arrange; wheel to zoom", this);
    info_label_->setStyleSheet("color: #94a3b8; font-size: 11px;");

    bar->addWidget(auto_layout_btn_);
    bar->addWidget(fit_btn_);
    bar->addWidget(zoom_in_btn_);
    bar->addWidget(zoom_out_btn_);
    bar->addSpacing(8);
    bar->addWidget(info_label_, 1);
    root->addLayout(bar);

    scene_ = new QGraphicsScene(this);
    view_ = new BlueprintGraphicsView(scene_, this);
    root->addWidget(view_, 1);

    connect(auto_layout_btn_, &QPushButton::clicked, this, &DialogueGraphView::AutoLayout);
    connect(fit_btn_, &QPushButton::clicked, this, &DialogueGraphView::FitAll);
    connect(zoom_in_btn_, &QPushButton::clicked, this, [this]() { view_->scale(1.2, 1.2); });
    connect(zoom_out_btn_, &QPushButton::clicked, this, [this]() { view_->scale(1.0 / 1.2, 1.0 / 1.2); });
}

void DialogueGraphView::SetAsset(const rpg::DialogueAsset* asset, const std::string& selected_node_id) {
    asset_ = asset;
    if (!selected_node_id.empty()) {
        selected_node_id_ = selected_node_id;
    }
    RebuildScene();
}

void DialogueGraphView::SelectNode(const std::string& node_id, bool center_on_node) {
    selected_node_id_ = node_id;
    rebuilding_ = true;
    scene_->clearSelection();
    if (const auto it = node_items_.find(node_id); it != node_items_.end() && it->second) {
        it->second->setSelected(true);
        if (center_on_node) {
            view_->centerOn(it->second);
        }
    }
    rebuilding_ = false;
}

void DialogueGraphView::Clear() {
    asset_ = nullptr;
    selected_node_id_.clear();
    rebuilding_ = true;
    scene_->clear();
    node_items_.clear();
    edge_items_.clear();
    rebuilding_ = false;
    info_label_->setText("No dialogue loaded");
}

void DialogueGraphView::RebuildScene() {
    rebuilding_ = true;
    scene_->clear();
    node_items_.clear();
    edge_items_.clear();

    if (!asset_ || asset_->nodes.empty()) {
        rebuilding_ = false;
        info_label_->setText("No nodes");
        return;
    }

    // BFS для определения достижимости и дефолтных уровней (если нет сохранённых координат)
    std::unordered_map<std::string, int> depth_of;
    std::unordered_map<int, std::vector<std::string>> cols;
    std::queue<std::string> q;

    const std::string start_id = util::ToLowerTrimmed(asset_->start_node);
    if (asset_->nodes.contains(start_id)) {
        depth_of[start_id] = 0;
        cols[0].push_back(start_id);
        q.push(start_id);
    }

    while (!q.empty()) {
        const std::string cur = q.front();
        q.pop();
        const int d = depth_of[cur];
        const auto& node = asset_->nodes.at(cur);

        auto visit_target = [&](std::string_view raw_next) {
            if (IsExitNext(raw_next)) return;
            const std::string t = util::ToLowerTrimmed(raw_next);
            if (asset_->nodes.contains(t) && !depth_of.contains(t)) {
                depth_of[t] = d + 1;
                cols[d + 1].push_back(t);
                q.push(t);
            }
        };

        for (const auto& ch : node.choices) {
            visit_target(ch.next);
            for (const auto& act : ch.actions) {
                if (act.type == rpg::DialogueActionType::SetNode) {
                    visit_target(act.text);
                }
            }
        }
        for (const auto& act : node.on_enter) {
            if (act.type == rpg::DialogueActionType::SetNode) {
                visit_target(act.text);
            }
        }
    }

    int max_depth = 0;
    for (const auto& [_, d] : depth_of) {
        max_depth = std::max(max_depth, d);
    }

    std::vector<std::string> sorted_ids;
    sorted_ids.reserve(asset_->nodes.size());
    for (const auto& [nid, _] : asset_->nodes) {
        sorted_ids.push_back(nid);
    }
    std::sort(sorted_ids.begin(), sorted_ids.end());

    std::vector<std::string> unreachable_col;
    for (const auto& nid : sorted_ids) {
        if (!depth_of.contains(nid)) {
            unreachable_col.push_back(nid);
        }
    }

    // Создаём карточки
    auto place_node = [&](const std::string& nid, qreal fallback_x, qreal fallback_y) {
        const auto& node = asset_->nodes.at(nid);
        const bool is_start = (nid == start_id);
        const bool is_reach = depth_of.contains(nid);
        auto* item = new DialogueGraphNodeItem(this, node, asset_->default_speaker, is_start, is_reach);
        if (node.has_editor_pos) {
            item->setPos(node.editor_x, node.editor_y);
        } else {
            item->setPos(fallback_x, fallback_y);
        }
        if (nid == selected_node_id_) {
            item->setSelected(true);
        }
        scene_->addItem(item);
        node_items_.emplace(nid, item);
    };

    constexpr qreal kColSpacing = 310.0;
    constexpr qreal kRowSpacing = 210.0;

    for (int col = 0; col <= max_depth; ++col) {
        const auto it = cols.find(col);
        if (it == cols.end()) continue;
        for (int row = 0; row < static_cast<int>(it->second.size()); ++row) {
            place_node(it->second[static_cast<std::size_t>(row)], col * kColSpacing, row * kRowSpacing);
        }
    }
    for (int row = 0; row < static_cast<int>(unreachable_col.size()); ++row) {
        place_node(unreachable_col[static_cast<std::size_t>(row)], (max_depth + 1) * kColSpacing, row * kRowSpacing);
    }

    RebuildEdges();
    rebuilding_ = false;

    info_label_->setText(
        QString("Nodes: %1  |  Cyan: Choice  Amber: Conditional  Purple: set_node  Red: Missing")
            .arg(asset_->nodes.size()));
}

void DialogueGraphView::RebuildEdges() {
    for (QGraphicsItem* item : edge_items_) {
        scene_->removeItem(item);
        delete item;
    }
    edge_items_.clear();

    if (!asset_) return;

    auto add_curve = [&](const QPointF& p1, const QPointF& p2, const QColor& color, Qt::PenStyle style) {
        const qreal dx = std::max<qreal>(60.0, std::abs(p2.x() - p1.x()) * 0.45);
        QPainterPath path(p1);
        path.cubicTo(QPointF(p1.x() + dx, p1.y()), QPointF(p2.x() - dx, p2.y()), p2);

        // Наконечник стрелки у цели
        const qreal ang = std::atan2(p2.y() - p1.y(), std::max<qreal>(20.0, dx));
        constexpr qreal kArrow = 8.0;
        QPolygonF head;
        head << p2
             << QPointF(p2.x() - kArrow * std::cos(ang - 0.45), p2.y() - kArrow * std::sin(ang - 0.45))
             << QPointF(p2.x() - kArrow * std::cos(ang + 0.45), p2.y() - kArrow * std::sin(ang + 0.45));

        auto* curve_item = scene_->addPath(path, QPen(color, 1.8, style, Qt::RoundCap));
        curve_item->setZValue(1.0);
        edge_items_.push_back(curve_item);

        auto* arrow_item = scene_->addPolygon(head, QPen(color, 1.0), QBrush(color));
        arrow_item->setZValue(1.1);
        edge_items_.push_back(arrow_item);
    };

    for (const auto& [nid, node] : asset_->nodes) {
        const auto src_it = node_items_.find(nid);
        if (src_it == node_items_.end()) continue;
        DialogueGraphNodeItem* src = src_it->second;

        for (int i = 0; i < static_cast<int>(node.choices.size()); ++i) {
            const auto& ch = node.choices[static_cast<std::size_t>(i)];
            if (IsExitNext(ch.next)) continue;

            const QPointF p1 = src->ChoiceOutputPortScenePos(i);
            const std::string target_id = util::ToLowerTrimmed(ch.next);
            const auto dst_it = node_items_.find(target_id);
            if (dst_it != node_items_.end()) {
                const QColor col = ch.condition.empty() ? QColor("#38bdf8") : QColor("#fbbf24");
                add_curve(p1, dst_it->second->InputPortScenePos(), col, Qt::SolidLine);
            } else {
                // Красный пунктирный хвост для битой ссылки
                const QPointF stub = p1 + QPointF(68.0, 0.0);
                add_curve(p1, stub, QColor("#ef4444"), Qt::DashLine);
            }

            for (const auto& act : ch.actions) {
                if (act.type == rpg::DialogueActionType::SetNode) {
                    const auto sn_it = node_items_.find(util::ToLowerTrimmed(act.text));
                    if (sn_it != node_items_.end()) {
                        add_curve(src->BottomCenterScenePos(), sn_it->second->InputPortScenePos(),
                                  QColor("#c084fc"), Qt::DashLine);
                    }
                }
            }
        }
    }
}

void DialogueGraphView::AutoLayout() {
    if (!asset_ || asset_->nodes.empty()) return;

    std::unordered_map<std::string, int> depth_of;
    std::unordered_map<int, std::vector<std::string>> cols;
    std::queue<std::string> q;

    const std::string start_id = util::ToLowerTrimmed(asset_->start_node);
    if (asset_->nodes.contains(start_id)) {
        depth_of[start_id] = 0;
        cols[0].push_back(start_id);
        q.push(start_id);
    }

    while (!q.empty()) {
        const std::string cur = q.front();
        q.pop();
        const int d = depth_of[cur];
        for (const auto& ch : asset_->nodes.at(cur).choices) {
            if (IsExitNext(ch.next)) continue;
            const std::string t = util::ToLowerTrimmed(ch.next);
            if (asset_->nodes.contains(t) && !depth_of.contains(t)) {
                depth_of[t] = d + 1;
                cols[d + 1].push_back(t);
                q.push(t);
            }
        }
    }

    int max_depth = 0;
    for (const auto& [_, d] : depth_of) max_depth = std::max(max_depth, d);

    std::vector<std::string> unreachable;
    for (const auto& [nid, _] : asset_->nodes) {
        if (!depth_of.contains(nid)) unreachable.push_back(nid);
    }
    std::sort(unreachable.begin(), unreachable.end());

    constexpr qreal kColSpacing = 310.0;
    constexpr qreal kRowSpacing = 210.0;

    rebuilding_ = true;
    std::vector<std::pair<std::string, QPointF>> moved;
    for (int col = 0; col <= max_depth; ++col) {
        const auto it = cols.find(col);
        if (it == cols.end()) continue;
        for (int row = 0; row < static_cast<int>(it->second.size()); ++row) {
            const std::string& nid = it->second[static_cast<std::size_t>(row)];
            if (const auto nit = node_items_.find(nid); nit != node_items_.end()) {
                const QPointF p(col * kColSpacing, row * kRowSpacing);
                nit->second->setPos(p);
                moved.emplace_back(nid, p);
            }
        }
    }
    for (int row = 0; row < static_cast<int>(unreachable.size()); ++row) {
        const std::string& nid = unreachable[static_cast<std::size_t>(row)];
        if (const auto nit = node_items_.find(nid); nit != node_items_.end()) {
            const QPointF p((max_depth + 1) * kColSpacing, row * kRowSpacing);
            nit->second->setPos(p);
            moved.emplace_back(nid, p);
        }
    }
    RebuildEdges();
    rebuilding_ = false;

    for (const auto& [nid, p] : moved) {
        emit nodePositionChanged(QString::fromStdString(nid),
                                 static_cast<float>(p.x()),
                                 static_cast<float>(p.y()));
    }
    FitAll();
}

void DialogueGraphView::FitAll() {
    if (!scene_ || scene_->items().isEmpty()) return;
    QRectF r = scene_->itemsBoundingRect().adjusted(-40.0, -40.0, 40.0, 40.0);
    view_->fitInView(r, Qt::KeepAspectRatio);
}

void DialogueGraphView::NotifyNodeSelected(const std::string& node_id) {
    selected_node_id_ = node_id;
    emit nodeSelected(QString::fromStdString(node_id));
}

void DialogueGraphView::NotifyNodeDoubleClicked(const std::string& node_id) {
    emit nodeDoubleClicked(QString::fromStdString(node_id));
}

void DialogueGraphView::NotifyNodeMoved(const std::string& node_id, float x, float y) {
    RebuildEdges();
    emit nodePositionChanged(QString::fromStdString(node_id), x, y);
}

} // namespace dequake::app