#include "replay-timeline.hpp"

#include "core-bridge.h"

#include <obs-module.h>

#include <QApplication>
#include <QEvent>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QPolygonF>
#include <QWheelEvent>

#include <algorithm>
#include <chrono>

namespace {

constexpr int kEdgeMargin = 2;
constexpr int kLabelGap = 2;
constexpr int kGrooveHeight = 6;
constexpr int kMarkerHeight = 8;
constexpr int kMarkHalfWidth = 5;
constexpr int kTickHeight = 10;
constexpr int kRulerMinSpacing = 72;
constexpr int kSelectionHeight = 16;

const QColor kAccent(242, 121, 61);
const QColor kTickColor(91, 98, 115);

/* Distinct band colours cycled over the selections. They are picked to stay
 * readable on the dark groove and to remain distinguishable from each other. */
const QColor kSelectionPalette[] = {
	QColor(242, 121, 61),  QColor(79, 163, 255),  QColor(82, 210, 115),  QColor(217, 107, 255),
	QColor(255, 210, 79),  QColor(255, 107, 107), QColor(79, 214, 214),  QColor(255, 158, 203),
};
constexpr int kSelectionPaletteSize = int(sizeof(kSelectionPalette) / sizeof(kSelectionPalette[0]));

/* The mirror is handed straight to the core, so the two layouts must agree. */
static_assert(sizeof(ReplaySelection) == sizeof(replay_core_timeline_selection),
	      "ReplaySelection must match replay_core_timeline_selection");

QString timelineText(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

qint64 steadyNowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

QString formatTime(qint64 usec)
{
	const qint64 total = std::max<qint64>(0, usec) / 1000000;
	const qint64 hours = total / 3600;
	const qint64 minutes = (total / 60) % 60;
	const qint64 seconds = total % 60;

	if (hours > 0) {
		return QStringLiteral("%1:%2:%3")
			.arg(hours)
			.arg(minutes, 2, 10, QLatin1Char('0'))
			.arg(seconds, 2, 10, QLatin1Char('0'));
	}

	return QStringLiteral("%1:%2")
		.arg(minutes, 2, 10, QLatin1Char('0'))
		.arg(seconds, 2, 10, QLatin1Char('0'));
}

/* Offset from the live edge in the scale's notation: "00:00" for now, "-mm:ss"
 * for anything older and "+mm:ss" for the reserved part past it. */
QString formatOffset(qint64 usec)
{
	if (usec < 0) {
		return QStringLiteral("+%1").arg(formatTime(-usec));
	}

	return usec == 0 ? formatTime(0) : QStringLiteral("-%1").arg(formatTime(usec));
}

/* Ruler labels and marker readouts share one bold face, so the scale reads as
 * a single control. */
QFont scaleFont(const QFont &base)
{
	QFont font = base;
	if (font.pointSizeF() > 0.0) {
		font.setPointSizeF(8.0);
	} else {
		font.setPixelSize(11);
	}

	font.setBold(true);
	return font;
}

} // namespace

ReplayTimeline::ReplayTimeline(QWidget *parent) : QWidget(parent)
{
	setMouseTracking(true);
	setCursor(Qt::PointingHandCursor);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	setMinimumHeight(preferredHeight());

	model_ = replay_core_timeline_create();
}

ReplayTimeline::~ReplayTimeline()
{
	replay_core_timeline_destroy(model_);
}

void ReplayTimeline::changeEvent(QEvent *event)
{
	QWidget::changeEvent(event);

	if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
		setMinimumHeight(preferredHeight());
		updateGeometry();
	}
}

QSize ReplayTimeline::sizeHint() const
{
	return QSize(640, preferredHeight());
}

int ReplayTimeline::axisY() const
{
	const QFontMetrics metrics(scaleFont(font()));
	return kEdgeMargin + metrics.height() + kLabelGap + kTickHeight / 2;
}

int ReplayTimeline::preferredHeight() const
{
	const QFontMetrics metrics(scaleFont(font()));
	const int markBottom = axisY() + kGrooveHeight / 2 + kMarkerHeight;
	return markBottom + kLabelGap + metrics.height() + kEdgeMargin;
}

void ReplayTimeline::refreshFromModel()
{
	struct replay_core_timeline_state state = {};
	replay_core_timeline_snapshot(model_, &state);

	rangeStart_ = state.range_start;
	rangeEnd_ = state.range_end;
	playhead_ = state.playhead;
	maxDuration_ = state.max_duration;
	zoomSpan_ = state.zoom_span;
	axisEnd_ = state.axis_end;
	hoverIndex_ = state.hover;
	highlightedIndex_ = state.highlighted;

	const int32_t count = replay_core_timeline_selections(model_, nullptr, 0);
	selections_.resize(count > 0 ? int(count) : 0);
	if (count > 0) {
		replay_core_timeline_selections(
			model_, reinterpret_cast<replay_core_timeline_selection *>(selections_.data()), count);
	}
}

void ReplayTimeline::applyEffects(const struct replay_core_timeline_effects &effects)
{
	refreshFromModel();

	switch (effects.cursor) {
	case 0:
		setCursor(Qt::ArrowCursor);
		break;
	case 1:
		setCursor(Qt::PointingHandCursor);
		break;
	case 2:
		setCursor(Qt::ClosedHandCursor);
		break;
	default:
		break;
	}

	if (effects.changed) {
		update();
	}
	if (effects.selections_changed) {
		notifySelectionChanged();
	}
	if (effects.playhead_changed) {
		notifyPlayheadChanged();
	}
	if (effects.go_live && onGoLive_) {
		onGoLive_();
	}
	if (effects.marker_clicked && onMarkerDoubleClicked_) {
		onMarkerDoubleClicked_(playhead_);
	}
}

struct replay_core_timeline_event ReplayTimeline::buildEvent(const QMouseEvent *event) const
{
	const QPoint pos = event->position().toPoint();

	struct replay_core_timeline_event out = {};
	out.x = pos.x();
	out.y = pos.y();
	out.width = width();
	out.axis_y = axisY();
	out.button = int(event->button());
	out.buttons = int(event->buttons());
	out.modifiers = int(event->modifiers());
	out.now_ms = steadyNowMs();
	out.double_click_ms = QApplication::doubleClickInterval();
	out.drag_distance = QApplication::startDragDistance();
	return out;
}

void ReplayTimeline::setRange(qint64 startUsec, qint64 endUsec)
{
	struct replay_core_timeline_effects effects;
	replay_core_timeline_set_range(model_, startUsec, endUsec, steadyNowMs(), &effects);
	applyEffects(effects);
}

void ReplayTimeline::setPlayhead(qint64 usec)
{
	struct replay_core_timeline_effects effects;
	replay_core_timeline_set_playhead(model_, usec, &effects);
	applyEffects(effects);
}

void ReplayTimeline::setMaxDuration(qint64 usec)
{
	struct replay_core_timeline_effects effects;
	replay_core_timeline_set_max_duration(model_, usec, &effects);
	applyEffects(effects);
}

void ReplayTimeline::resetZoom()
{
	struct replay_core_timeline_effects effects;
	replay_core_timeline_reset_zoom(model_, &effects);
	applyEffects(effects);
}

void ReplayTimeline::setSelections(const QVector<ReplaySelection> &selections)
{
	QVector<replay_core_timeline_selection> converted;
	converted.reserve(selections.size());
	for (const ReplaySelection &selection : selections) {
		converted.append(replay_core_timeline_selection{selection.startUsec, selection.endUsec});
	}

	struct replay_core_timeline_effects effects;
	replay_core_timeline_set_selections(model_, converted.constData(), int32_t(converted.size()), &effects);
	applyEffects(effects);
}

QColor ReplayTimeline::selectionColor(int index) const
{
	return kSelectionPalette[((index % kSelectionPaletteSize) + kSelectionPaletteSize) % kSelectionPaletteSize];
}

void ReplayTimeline::setHighlightedSelection(int index)
{
	struct replay_core_timeline_effects effects;
	replay_core_timeline_set_highlighted(model_, index, &effects);
	applyEffects(effects);
}

void ReplayTimeline::removeSelection(int index)
{
	struct replay_core_timeline_effects effects;
	replay_core_timeline_remove_selection(model_, index, &effects);
	applyEffects(effects);
}

void ReplayTimeline::clearSelections()
{
	struct replay_core_timeline_effects effects;
	replay_core_timeline_clear_selections(model_, &effects);
	applyEffects(effects);
}

void ReplayTimeline::moveSelectionEndpoint(qint64 usec)
{
	struct replay_core_timeline_effects effects;
	replay_core_timeline_move_selection_endpoint(model_, usec, &effects);
	applyEffects(effects);
}

qint64 ReplayTimeline::fullAxisSpan() const
{
	const qint64 buffered = rangeEnd_ - rangeStart_;
	return std::max(maxDuration_, buffered);
}

qint64 ReplayTimeline::axisLead() const
{
	return fullAxisSpan() / 6;
}

qint64 ReplayTimeline::axisSpan() const
{
	const qint64 full = fullAxisSpan() + 2 * axisLead();
	if (zoomSpan_ > 0 && zoomSpan_ < full) {
		return zoomSpan_;
	}
	return full;
}

qint64 ReplayTimeline::liveAxisEnd() const
{
	return rangeEnd_ + axisLead();
}

qint64 ReplayTimeline::axisEnd() const
{
	return zoomSpan_ > 0 ? axisEnd_ : liveAxisEnd();
}

qint64 ReplayTimeline::axisStart() const
{
	return axisEnd() - axisSpan();
}

QRect ReplayTimeline::grooveRect() const
{
	const int y = axisY() - kGrooveHeight / 2;
	/* Leave room for the marker triangles at both ends of the track. */
	return QRect(6, y, std::max(1, width() - 12), kGrooveHeight);
}

int ReplayTimeline::positionAtTime(qint64 usec) const
{
	const QRect groove = grooveRect();
	const qint64 span = axisSpan();
	if (span <= 0) {
		return groove.left();
	}

	const double ratio =
		double(std::clamp<qint64>(usec, axisStart(), axisEnd()) - axisStart()) / double(span);
	return groove.left() + int(ratio * double(groove.width()));
}

void ReplayTimeline::drawRuler(QPainter &painter, int left, int width, int axisLine) const
{
	const qint64 span = axisSpan();
	if (span <= 0 || width <= 0) {
		return;
	}

	/* Ticks are anchored on the live edge and step backwards, because the useful
	 * reading is "how long ago was this moment", not an absolute time. */
	static const int kSteps[] = {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600};

	const double seconds = double(span) / 1000000.0;
	const double pixelsPerSecond = double(width) / seconds;

	int step = kSteps[(int)(sizeof(kSteps) / sizeof(kSteps[0])) - 1];
	for (int candidate : kSteps) {
		if (double(candidate) * pixelsPerSecond >= double(kRulerMinSpacing)) {
			step = candidate;
			break;
		}
	}

	const QFont rulerFont = scaleFont(font());
	painter.setFont(rulerFont);

	const QFontMetrics metrics(rulerFont);
	const int baseline = axisLine - kTickHeight / 2 - kLabelGap - metrics.descent();

	/* The axis reserves part of its width past "now", so start on the step grid
	 * there and let the reserved part carry its own +mm:ss labels. */
	const qint64 stepUsec = qint64(step) * 1000000;
	const qint64 firstOffset = (axisLead() / stepUsec) * stepUsec;

	for (qint64 offset = -firstOffset;; offset += stepUsec) {
		const qint64 tickTime = rangeEnd_ - offset;
		if (tickTime < axisStart()) {
			break;
		}
		if (tickTime > axisEnd()) {
			continue;
		}

		const int x = positionAtTime(tickTime);
		if (x < left || x > left + width) {
			continue;
		}

		painter.setPen(Qt::NoPen);
		painter.fillRect(QRectF(x, axisLine - kTickHeight / 2.0, 1, kTickHeight), kTickColor);

		const QString label = formatOffset(offset);
		const int textWidth = metrics.horizontalAdvance(label);
		const int maxX = this->width() - textWidth - 2;
		const int textX = maxX > 2 ? std::clamp(x - textWidth / 2, 2, maxX) : 2;

		painter.setPen(QColor(255, 255, 255, 110));
		painter.drawText(textX, baseline, label);
	}
}

void ReplayTimeline::notifySelectionChanged()
{
	if (highlightedIndex_ >= selections_.size())
		highlightedIndex_ = -1;
	if (onSelectionsChanged_) {
		onSelectionsChanged_();
	}
}

void ReplayTimeline::notifyPlayheadChanged()
{
	if (onPlayheadChanged_) {
		onPlayheadChanged_(playhead_);
	}
}

void ReplayTimeline::paintEvent(QPaintEvent *event)
{
	Q_UNUSED(event);

	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing, true);
	painter.setRenderHint(QPainter::TextAntialiasing, true);

	const QRect groove = grooveRect();
	const int axis = axisY();
	const bool enabled = isEnabled();
	const bool hasRange = rangeEnd_ > rangeStart_;

	const QColor trackColor = enabled ? QColor(46, 48, 54) : QColor(38, 39, 43);
	const QColor bufferedColor = enabled ? kAccent : QColor(kAccent.red(), kAccent.green(), kAccent.blue(), 120);

	/* Selections are translucent bands behind the groove, so the axis stays on
	 * top of them. */
	if (hasRange) {
		for (int i = 0; i < selections_.size(); ++i) {
			const ReplaySelection &selection = selections_[i];
			const int left = positionAtTime(selection.startUsec);
			const int right = positionAtTime(selection.endUsec);
			const bool hovered = i == hoverIndex_;
			const bool highlighted = i == highlightedIndex_;

			QColor band = selectionColor(i);
			band.setAlpha(highlighted ? 210 : (hovered ? 140 : 100));
			const QRectF rect(left + 1, axis - kSelectionHeight / 2.0,
					  std::max(1, right - left - 2), kSelectionHeight);
			painter.setPen(Qt::NoPen);
			painter.setBrush(band);
			painter.drawRect(rect);

			if (highlighted) {
				painter.setPen(QPen(QColor(255, 255, 255, 220), 1));
				painter.setBrush(Qt::NoBrush);
				painter.drawRect(rect.adjusted(0.5, 0.5, -0.5, -0.5));
			}
		}
	}

	/* Ticks first: the groove then covers their middle, leaving only the ends
	 * visible. */
	if (axisSpan() > 0) {
		drawRuler(painter, groove.left(), groove.width(), axis);
	}

	painter.setPen(Qt::NoPen);
	painter.setBrush(trackColor);
	painter.drawRoundedRect(QRectF(groove), kGrooveHeight / 2.0, kGrooveHeight / 2.0);

	if (!hasRange) {
		painter.setPen(QColor(255, 255, 255, enabled ? 95 : 60));
		painter.drawText(QRect(groove.left(), axis - 9, groove.width(), 18), Qt::AlignCenter,
				 timelineText("ReplayPro.NoData"));
		return;
	}

	/* The buffered stretch is painted in the accent colour, like the mixer's
	 * level fill. */
	const int bufferedLeft = positionAtTime(rangeStart_);
	const int bufferedRight = positionAtTime(rangeEnd_);
	if (bufferedRight > bufferedLeft) {
		painter.setBrush(bufferedColor);
		painter.drawRoundedRect(QRectF(bufferedLeft, groove.top(), bufferedRight - bufferedLeft, groove.height()),
					kGrooveHeight / 2.0, kGrooveHeight / 2.0);
	}

	/* Both markers are upright triangles under the axis: the buffered start in
	 * the accent colour and the playback point in white. */
	const int bufferedX = positionAtTime(rangeStart_);
	const int playheadX = positionAtTime(playhead_);
	const int markTop = groove.bottom() + 1;
	const int markBottom = markTop + kMarkerHeight;

	auto drawMarker = [&](int x, const QColor &color) {
		QPolygonF triangle;
		triangle << QPointF(x, markTop) << QPointF(x - kMarkHalfWidth, markBottom)
			 << QPointF(x + kMarkHalfWidth, markBottom);
		painter.setPen(Qt::NoPen);
		painter.setBrush(color);
		painter.drawPolygon(triangle);
	};

	drawMarker(bufferedX, bufferedColor);
	drawMarker(playheadX, enabled ? QColor(255, 255, 255, 235) : QColor(255, 255, 255, 150));

	/* The time each marker sits at, printed right under it and moving with it. */
	const QFont labelFont = scaleFont(font());
	const QFontMetrics labelMetrics(labelFont);
	const int labelBaseline = height() - kEdgeMargin - labelMetrics.descent();

	painter.setFont(labelFont);

	const auto labelRect = [&](int x, const QString &text) {
		const int textWidth = labelMetrics.horizontalAdvance(text);
		const int maxX = this->width() - textWidth - 2;
		const int left = maxX > 2 ? std::clamp(x - textWidth / 2, 2, maxX) : 2;
		return QRect(left, labelBaseline - labelMetrics.ascent(), textWidth, labelMetrics.height());
	};

	/* Both readouts are offsets from the live edge, like the ruler. */
	const QString bufferedText = formatOffset(rangeEnd_ - rangeStart_);
	const QString positionText = formatOffset(rangeEnd_ - playhead_);

	const QRect positionLabel = labelRect(playheadX, positionText);
	QRect bufferedLabel = labelRect(bufferedX, bufferedText);

	/* Keep the two readouts apart when the markers are close together. */
	if (bufferedLabel.intersects(positionLabel)) {
		bufferedLabel.moveRight(positionLabel.left() - 4);
		if (bufferedLabel.left() < 2) {
			bufferedLabel.moveLeft(2);
		}
	}

	painter.setPen(QColor(255, 255, 255, 110));
	painter.drawText(bufferedLabel.left(), labelBaseline, bufferedText);
	painter.drawText(positionLabel.left(), labelBaseline, positionText);
}

void ReplayTimeline::mousePressEvent(QMouseEvent *event)
{
	const Qt::MouseButton button = event->button();
	const bool handled = button == Qt::LeftButton || button == Qt::RightButton;

	struct replay_core_timeline_effects effects;
	const struct replay_core_timeline_event forward = buildEvent(event);
	replay_core_timeline_mouse_press(model_, &forward, &effects);
	applyEffects(effects);

	if (handled) {
		event->accept();
	} else {
		QWidget::mousePressEvent(event);
	}
}

void ReplayTimeline::mouseMoveEvent(QMouseEvent *event)
{
	struct replay_core_timeline_effects effects;
	const struct replay_core_timeline_event forward = buildEvent(event);
	replay_core_timeline_mouse_move(model_, &forward, &effects);
	applyEffects(effects);
}

void ReplayTimeline::mouseReleaseEvent(QMouseEvent *event)
{
	struct replay_core_timeline_effects effects;
	const struct replay_core_timeline_event forward = buildEvent(event);
	replay_core_timeline_mouse_release(model_, &forward, &effects);
	applyEffects(effects);

	if (event->button() != Qt::LeftButton) {
		QWidget::mouseReleaseEvent(event);
	}
}

void ReplayTimeline::mouseDoubleClickEvent(QMouseEvent *event)
{
	struct replay_core_timeline_effects effects;
	const struct replay_core_timeline_event forward = buildEvent(event);
	replay_core_timeline_mouse_double_click(model_, &forward, &effects);
	applyEffects(effects);
	event->accept();
}

void ReplayTimeline::wheelEvent(QWheelEvent *event)
{
	const int delta = event->angleDelta().y();
	if (delta == 0 || rangeEnd_ <= rangeStart_) {
		event->ignore();
		return;
	}

	const qint64 full = fullAxisSpan() + 2 * axisLead();
	if (full <= 0 || grooveRect().width() <= 0) {
		event->ignore();
		return;
	}

	struct replay_core_timeline_effects effects;
	replay_core_timeline_wheel(model_, delta, int(event->position().x()), width(), &effects);
	applyEffects(effects);
	event->accept();
}

void ReplayTimeline::leaveEvent(QEvent *event)
{
	QWidget::leaveEvent(event);

	struct replay_core_timeline_effects effects;
	replay_core_timeline_leave(model_, &effects);
	applyEffects(effects);
}
