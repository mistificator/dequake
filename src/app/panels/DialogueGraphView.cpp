#include "DialogueGraphView.hpp"
#include "rpg/DialogueEngine.hpp"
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

bool IsSelfTarget(std::string_view target) noexcept {
    const std::string low = util::ToLowerTrimmed(target);
    return low.empty() || low == "self";
}

class PortalBadgeItem final : public QGraphicsItem {
public:
    explicit PortalBadgeItem(QString label)
        : label_(std::move(label)) {
        QFont font("Consolas", 8, QFont::Bold);
        const int tw = QFontMetrics(font).horizontalAdvance(label_);
        width_ = std::clamp<qreal>(static_cast<qreal>(tw) + 16.0, 56.0, 210.0);
        setZValue(1.5);
    }

    QRectF boundingRect() const override {
        return QRectF(0.0, -kHeight * 0.5, width_, kHeight);
    }

    void paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*) override {
        const QRectF r(0.0, -kHeight * 0.5, width_, kHeight);
        painter->setPen(QPen(QColor("#2dd4bf"), 1.3));
        painter->setBrush(QColor("#112c2b"));
        painter->drawRoundedRect(r, 5.0, 5.0);

        QFont font("Consolas", 8, QFont::Bold);
        painter->setFont(font);
        painter->setPen(QColor("#99f6e4"));
        const QString elided = QFontMetrics(font).elidedText(
            label_, Qt::ElideRight, static_cast<int>(width_ - 10.0));
        painter->drawText(r.adjusted(5.0, 0.0, -5.0, 0.0), Qt::AlignVCenter | Qt::AlignLeft, elided);
    }

private:
    static constexpr qreal kHeight = 20.0;
    QString label_;
    qreal width_ = 96.0;
};

class RedirectsCardItem final : public QGraphicsItem {
public:
    explicit RedirectsCardItem(const std::vector<rpg::DialogueRedirect>& redirects)
        : total_count_(static_cast<int>(redirects.size())) {
        const std::size_t shown = std::min<std::size_t>(redirects.size(), 5U);
        lines_.reserve(shown);
        for (std::size_t i = 0; i < shown; ++i) {
            const auto& r = redirects[i];
            QString target = QString::fromStdString(r.dialogue_id);
            if (!r.start_node.empty()) {
                target += "@" + QString::fromStdString(r.start_node);
            }
            const QString cond = r.condition.empty()
                                     ? QString("always")
                                     : QString::fromStdString(r.condition);
            lines_.push_back(QString("if %1 -> %2").arg(cond, target));
        }
        const int extra = (total_count_ > static_cast<int>(shown)) ? 1 : 0;
        height_ = 24.0 + (static_cast<int>(lines_.size()) + extra) * 15.0 + 6.0;
        setZValue(1.6);
    }

    qreal Height() const noexcept { return height_; }

    QRectF boundingRect() const override {
        return QRectF(0.0, 0.0, kCardWidth, height_);
    }

    void paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*) override {
        const QRectF r(0.0, 0.0, kCardWidth, height_);
        painter->setPen(QPen(QColor("#2dd4bf"), 1.4, Qt::DashLine));
        painter->setBrush(QColor("#13232c"));
        painter->drawRoundedRect(r, 6.0, 6.0);

        QFont hdr("Consolas", 8, QFont::Bold);
        painter->setFont(hdr);
        painter->setPen(QColor("#5eead4"));
        painter->drawText(QRectF(8.0, 4.0, kCardWidth - 16.0, 16.0),
                          Qt::AlignVCenter | Qt::AlignLeft,
                          QString("ENTRY REDIRECTS (%1)").arg(total_count_));

        QFont row_font("Consolas", 7);
        painter->setFont(row_font);
        QFontMetrics fm(row_font);
        painter->setPen(QColor("#cbd5e1"));
        qreal y = 22.0;
        for (const auto& ln : lines_) {
            painter->drawText(QRectF(8.0, y, kCardWidth - 16.0, 14.0),
                              Qt::AlignVCenter | Qt::AlignLeft,
                              fm.elidedText(ln, Qt::ElideRight, static_cast<int>(kCardWidth - 16.0)));
            y += 15.0;
        }
        if (total_count_ > static_cast<int>(lines_.size())) {
            painter->setPen(QColor("#94a3b8"));
            painter->drawText(QRectF(8.0, y, kCardWidth - 16.0, 14.0),
                              Qt::AlignVCenter | Qt::AlignLeft,
                              QString("... +%1 more").arg(total_count_ - static_cast<int>(lines_.size())));
        }
    }

private:
    int total_count_ = 0;
    std::vector<QString> lines_;
    qreal height_ = 48.0;
};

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

        for (const auto& act : node.on_enter) {
            if (act.type == rpg::DialogueActionType::SetDialogue) {
                has_set_dialogue_ = true;
            }
        }

        choices_.reserve(node.choices.size());
        for (const auto& ch : node.choices) {
            ChoiceVisual cv;
            cv.text = QString::fromStdString(ch.text);
            cv.next = ch.next;
            cv.has_condition = !ch.condition.empty();
            cv.is_exit = IsExitNext(ch.next);
            std::string ext_dlg, ext_node;
            cv.is_external = !cv.is_exit && rpg::DialogueEngine::ParseExternalTarget(ch.next, ext_dlg, ext_node);
            for (const auto& act : ch.actions) {
                if (act.type == rpg::DialogueActionType::SetDialogue) {
                    has_set_dialogue_ = true;
                }
            }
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

    QPointF TopCenterScenePos() const {
        return mapToScene(QPointF(kCardWidth * 0.5, 0.0));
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
        painter->drawText(QRectF(10.0, 3.0, kCardWidth - 98.0, kHeaderHeight - 4.0),
                          Qt::AlignVCenter | Qt::AlignLeft,
                          QFontMetrics(title_font).elidedText(id_str, Qt::ElideRight, static_cast<int>(kCardWidth - 100.0)));

        QString badges;
        if (is_start_) badges += "START ";
        if (has_set_dialogue_) badges += "DLG ";
        if (has_sound_) badges += "SND ";
        if (has_portrait_) badges += "PIC ";
        if (on_enter_count_ > 0) badges += QString("A%1").arg(on_enter_count_);

        QFont badge_font("Consolas", 7, QFont::Bold);
        painter->setFont(badge_font);
        painter->setPen(has_set_dialogue_ ? QColor("#5eead4") : QColor("#93c5fd"));
        painter->drawText(QRectF(kCardWidth - 94.0, 3.0, 86.0, kHeaderHeight - 4.0),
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
                const int right_pad = ch.is_exit ? 54 : (ch.is_external ? 50 : 26);
                const QString label = ch_fm.elidedText(
                    prefix + ch.text, Qt::ElideRight, static_cast<int>(kCardWidth) - right_pad);

                const QColor txt_col = ch.is_external
                                           ? QColor("#99f6e4")
                                           : (ch.has_condition ? QColor("#fde68a") : QColor("#e2e8f0"));
                painter->setPen(txt_col);
                painter->drawText(QRectF(10.0, ry, kCardWidth - 24.0, kChoiceRowHeight),
                                  Qt::AlignVCenter | Qt::AlignLeft, label);

                if (ch.is_exit) {
                    painter->setPen(QColor("#4ade80"));
                    painter->drawText(QRectF(kCardWidth - 44.0, ry, 36.0, kChoiceRowHeight),
                                      Qt::AlignVCenter | Qt::AlignRight, "[END]");
                } else {
                    if (ch.is_external) {
                        painter->setPen(QColor("#2dd4bf"));
                        painter->drawText(QRectF(kCardWidth - 42.0, ry, 32.0, kChoiceRowHeight),
                                          Qt::AlignVCenter | Qt::AlignRight, "[@]");
                    }
                    painter->setPen(QPen(QColor("#0f172a"), 1.0));
                    const QColor port_col = ch.is_external
                                                ? QColor("#2dd4bf")
                                                : (ch.has_condition ? QColor("#fbbf24") : QColor("#38bdf8"));
                    painter->setBrush(port_col);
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
        bool is_external = false;
    };

    DialogueGraphView* owner_ = nullptr;
    std::string node_id_;
    QString speaker_;
    QString text_preview_;
    bool is_start_ = false;
    bool is_reachable_ = true;
    bool has_sound_ = false;
    bool has_portrait_ = false;
    bool has_set_dialogue_ = false;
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
            std::string ext_dlg, ext_node;
            if (rpg::DialogueEngine::ParseExternalTarget(raw_next, ext_dlg, ext_node)) return;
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
                if (act.type == rpg::DialogueActionType::SetNode && IsSelfTarget(act.target)) {
                    visit_target(act.text);
                }
            }
        }
        for (const auto& act : node.on_enter) {
            if (act.type == rpg::DialogueActionType::SetNode && IsSelfTarget(act.target)) {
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

    const QString red_prefix = asset_->redirects.empty()
                                   ? QString{}
                                   : QString("Redirects: %1  |  ").arg(asset_->redirects.size());
    info_label_->setText(
        red_prefix +
        QString("Nodes: %1  |  Cyan: Choice  Amber: If  Teal: External (@)  Purple: set_node  Red: Missing")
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
        const qreal dx = std::max<qreal>(52.0, std::abs(p2.x() - p1.x()) * 0.45);
        QPainterPath path(p1);
        path.cubicTo(QPointF(p1.x() + dx, p1.y()), QPointF(p2.x() - dx, p2.y()), p2);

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

    // Карточка правил Entry Redirects над стартовым узлом (если заданы)
    if (!asset_->redirects.empty()) {
        const std::string start_id = util::ToLowerTrimmed(asset_->start_node);
        if (const auto sit = node_items_.find(start_id); sit != node_items_.end()) {
            auto* rcard = new RedirectsCardItem(asset_->redirects);
            const QPointF sp = sit->second->pos();
            rcard->setPos(sp.x(), sp.y() - rcard->Height() - 28.0);
            scene_->addItem(rcard);
            edge_items_.push_back(rcard);

            const QPointF from(sp.x() + kCardWidth * 0.5, sp.y() - 28.0);
            const QPointF to = sit->second->TopCenterScenePos();
            QPainterPath line(from);
            line.lineTo(to);
            auto* link_item = scene_->addPath(line, QPen(QColor("#2dd4bf"), 1.6, Qt::DashLine));
            link_item->setZValue(1.0);
            edge_items_.push_back(link_item);

            QPolygonF head;
            head << to << QPointF(to.x() - 5.0, to.y() - 8.0) << QPointF(to.x() + 5.0, to.y() - 8.0);
            auto* arrow_item = scene_->addPolygon(head, QPen(QColor("#2dd4bf"), 1.0), QBrush(QColor("#2dd4bf")));
            arrow_item->setZValue(1.1);
            edge_items_.push_back(arrow_item);
        }
    }

    for (const auto& [nid, node] : asset_->nodes) {
        const auto src_it = node_items_.find(nid);
        if (src_it == node_items_.end()) continue;
        DialogueGraphNodeItem* src = src_it->second;

        auto draw_set_node_links = [&](const std::vector<rpg::DialogueAction>& actions) {
            for (const auto& act : actions) {
                if (act.type == rpg::DialogueActionType::SetNode && IsSelfTarget(act.target)) {
                    const auto sn_it = node_items_.find(util::ToLowerTrimmed(act.text));
                    if (sn_it != node_items_.end()) {
                        add_curve(src->BottomCenterScenePos(), sn_it->second->InputPortScenePos(),
                                  QColor("#c084fc"), Qt::DashLine);
                    }
                }
            }
        };

        draw_set_node_links(node.on_enter);

        for (int i = 0; i < static_cast<int>(node.choices.size()); ++i) {
            const auto& ch = node.choices[static_cast<std::size_t>(i)];
            draw_set_node_links(ch.actions);

            if (IsExitNext(ch.next)) continue;

            const QPointF p1 = src->ChoiceOutputPortScenePos(i);
            std::string ext_dlg, ext_node;
            if (rpg::DialogueEngine::ParseExternalTarget(ch.next, ext_dlg, ext_node)) {
                // Внешний переход в другой диалог: бирюзовая стрелка + бейдж портала
                const QPointF p2 = p1 + QPointF(54.0, 0.0);
                add_curve(p1, p2, QColor("#2dd4bf"), Qt::DashLine);

                QString badge_text = "-> " + QString::fromStdString(ext_dlg);
                if (!ext_node.empty()) {
                    badge_text += "@" + QString::fromStdString(ext_node);
                }
                auto* badge = new PortalBadgeItem(badge_text);
                badge->setPos(p2 + QPointF(4.0, 0.0));
                scene_->addItem(badge);
                edge_items_.push_back(badge);
                continue;
            }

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
            std::string ext_dlg, ext_node;
            if (rpg::DialogueEngine::ParseExternalTarget(ch.next, ext_dlg, ext_node)) continue;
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
