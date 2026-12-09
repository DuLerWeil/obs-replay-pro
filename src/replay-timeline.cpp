#include "replay-timeline.hpp"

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
#include <cmath>
#include <cstdlib>

namespace {

constexpr int kEdgeMargin = 2;
constexpr int kLabelGap = 2;
constexpr int kGrooveHeight = 6;
constexpr int kMarkerHeight = 8;
constexpr int kMarkHalfWidth = 5;
constexpr int kTickHeight = 10;
constexpr int kRulerMinSpacing = 72;
constexpr int kSelectionHeight = 16;
constexpr qint64 kMinSelectionUsec = 100000;
constexpr qint64 kMinZoomSpan = 2000000;

const QColor kAccent(242, 121, 61);
const QColor kTickColor(91, 98, 115);

/* Distinct band colours cycled over the selections. They are picked to stay
 * readable on the dark groove and to remain distinguishable from each other. */
const QColor kSelectionPalette[] = {
	QColor(242, 121, 61),  QColor(79, 163, 255),  QColor(82, 210, 115),  QColor(217, 107, 255),
	QColor(255, 210, 79),  QColor(255, 107, 107), QColor(79, 214, 214),  QColor(255, 158, 203),
};
constexpr int kSelectionPaletteSize = int(sizeof(kSelectionPalette) / sizeof(kSelectionPalette[0]));

QString timelineText(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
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

void ReplayTimeline::setRange(qint64 startUsec, qint64 endUsec)
{
	if (startUsec < 0) {
		startUsec = 0;
	}
	if (endUsec < startUsec) {
		endUsec = startUsec;
	}

	if (rangeEnd_ > rangeStart_) {
		if (playhead_ < startUsec) {
			playhead_ = startUsec;
		}
		if (playhead_ > endUsec) {
			playhead_ = endUsec;
		}
	} else {
		playhead_ = startUsec;
	}

	if (rangeStart_ == startUsec && rangeEnd_ == endUsec) {
		return;
	}

	rangeStart_ = startUsec;
	rangeEnd_ = endUsec;
	clampZoom();

	/* A selection that ends at "now" keeps ending at "now": the buffer rolled
	 * forward, so the right side has to move with it. */
	if (selectionFollowsLive_) {
		if (selections_.isEmpty()) {
			selectionFollowsLive_ = false;
		} else {
			updateLiveSelection();
		}
	}

	/* Fixed clips follow the same rule replay-panel uses: clamp them into the
	 * window and drop whatever the rolled-out history no longer covers. */
	bool dropped = false;
	for (int i = selections_.size() - 1; i >= 0; --i) {
		ReplaySelection &selection = selections_[i];
		selection.startUsec = std::clamp(selection.startUsec, rangeStart_, rangeEnd_);
		selection.endUsec = std::clamp(selection.endUsec, rangeStart_, rangeEnd_);
		if (selection.endUsec - selection.startUsec < kMinSelectionUsec) {
			selections_.remove(i);
			dropped = true;
		}
	}
	if (hoverIndex_ >= selections_.size()) {
		hoverIndex_ = -1;
	}
	if (dropped) {
		notifySelectionChanged();
	}

	update();
}

void ReplayTimeline::setPlayhead(qint64 usec)
{
	if (usec < rangeStart_) {
		usec = rangeStart_;
	}
	if (rangeEnd_ > rangeStart_ && usec > rangeEnd_) {
		usec = rangeEnd_;
	}
	if (playhead_ == usec) {
		return;
	}

	playhead_ = usec;
	update();
}

void ReplayTimeline::setMaxDuration(qint64 usec)
{
	if (usec < 0) {
		usec = 0;
	}
	if (maxDuration_ == usec) {
		return;
	}

	maxDuration_ = usec;
	clampZoom();
	update();
}

void ReplayTimeline::resetZoom()
{
	if (zoomSpan_ == 0) {
		return;
	}

	zoomSpan_ = 0;
	axisEnd_ = liveAxisEnd();
	update();
}

void ReplayTimeline::setSelections(const QVector<ReplaySelection> &selections)
{
	selections_ = selections;
	if (highlightedIndex_ >= selections_.size())
		highlightedIndex_ = -1;
	update();
}

QColor ReplayTimeline::selectionColor(int index) const
{
	return kSelectionPalette[((index % kSelectionPaletteSize) + kSelectionPaletteSize) % kSelectionPaletteSize];
}

void ReplayTimeline::setHighlightedSelection(int index)
{
	index = (index >= 0 && index < selections_.size()) ? index : -1;
	if (highlightedIndex_ == index)
		return;

	highlightedIndex_ = index;
	update();
}

void ReplayTimeline::removeSelection(int index)
{
	if (index < 0 || index >= selections_.size())
		return;

	selections_.remove(index);
	if (highlightedIndex_ == index)
		highlightedIndex_ = -1;
	else if (highlightedIndex_ > index)
		--highlightedIndex_;

	if (selectionFollowsLive_ && selections_.isEmpty())
		selectionFollowsLive_ = false;
	if (hoverIndex_ >= selections_.size())
		hoverIndex_ = -1;

	update();
	notifySelectionChanged();
}

void ReplayTimeline::clearSelections()
{
	selectionFollowsLive_ = false;
	highlightedIndex_ = -1;
	if (selections_.isEmpty()) {
		return;
	}

	selections_.clear();
	hoverIndex_ = -1;
	update();
	notifySelectionChanged();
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

void ReplayTimeline::clampZoom()
{
	const qint64 full = fullAxisSpan() + 2 * axisLead();
	if (zoomSpan_ <= 0 || zoomSpan_ >= full) {
		zoomSpan_ = 0;
		axisEnd_ = liveAxisEnd();
		return;
	}

	axisEnd_ = std::clamp(axisEnd_, rangeStart_, liveAxisEnd());
}

qint64 ReplayTimeline::rawTimeAtPosition(int x) const
{
	const QRect groove = grooveRect();
	const qint64 span = axisSpan();
	if (span <= 0 || groove.width() <= 0) {
		return rangeStart_;
	}

	const int clamped = std::clamp(x, groove.left(), groove.left() + groove.width());
	const double ratio = double(clamped - groove.left()) / double(groove.width());
	return axisStart() + qint64(ratio * double(span));
}

qint64 ReplayTimeline::timeAtPosition(int x) const
{
	return std::clamp<qint64>(rawTimeAtPosition(x), rangeStart_, rangeEnd_);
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

/* Refreshes the end of a selection that follows the live edge. The dock only
 * needs to rebuild its list a few times a second, so the notification is
 * throttled while the end itself moves on every buffer tick. */
void ReplayTimeline::updateLiveSelection()
{
	if (rangeEnd_ <= rangeStart_) {
		return;
	}

	ReplaySelection &selection = selections_.last();
	selection.endUsec = rangeEnd_;
	selection.startUsec = std::clamp(selection.startUsec, rangeStart_, rangeEnd_);

	if (selection.endUsec - selection.startUsec < kMinSelectionUsec) {
		selections_.removeLast();
		selectionFollowsLive_ = false;
		notifySelectionChanged();
		return;
	}

	const qint64 now = std::chrono::duration_cast<std::chrono::milliseconds>(
				   std::chrono::steady_clock::now().time_since_epoch())
				   .count();
	if (now - lastLiveEmitMs_ >= 250) {
		lastLiveEmitMs_ = now;
		notifySelectionChanged();
	}
}

/* Drops a zero-length selection left behind by a click without a drag. */
void ReplayTimeline::trimLastSelection()
{
	if (selections_.isEmpty()) {
		return;
	}

	const ReplaySelection &selection = selections_.last();
	if (selection.endUsec - selection.startUsec < kMinSelectionUsec)
		selections_.removeLast();
}

void ReplayTimeline::setSelectionEndAt(int x)
{
	/* Past the live edge the right double click drops every selection, the same
	 * gesture the double-click handler uses there. */
	if (rawTimeAtPosition(x) > rangeEnd_) {
		clearSelections();
		return;
	}

	const qint64 time = timeAtPosition(x);

	/* End the last clip here, or start one from the buffer's beginning when
	 * there is no clip yet. */
	qint64 start = rangeStart_;
	if (!selections_.isEmpty()) {
		const ReplaySelection &last = selections_.last();
		if (last.endUsec - last.startUsec >= kMinSelectionUsec) {
			start = last.startUsec;
		}
	}

	if (time - start < kMinSelectionUsec) {
		return;
	}

	if (selections_.isEmpty()) {
		selections_.append(ReplaySelection{start, time});
	} else {
		selections_.last() = ReplaySelection{start, time};
	}

	selectionFollowsLive_ = false;
	update();
	notifySelectionChanged();
}

void ReplayTimeline::moveSelectionEndpoint(qint64 usec)
{
	const qint64 time = std::clamp(usec, rangeStart_, rangeEnd_);

	if (selections_.isEmpty()) {
		/* No clip yet: the marker is the start and the end stays at the live
		 * edge, so the clip keeps growing instead of ending here. */
		if (rangeEnd_ - time < kMinSelectionUsec) {
			return;
		}

		selections_.append(ReplaySelection{time, rangeEnd_});
		selectionFollowsLive_ = true;
		update();
		notifySelectionChanged();
		return;
	}

	/* Grab whichever end of the last selection the playhead is closer to. */
	ReplaySelection &selection = selections_.last();
	const qint64 end = selectionFollowsLive_ ? rangeEnd_ : selection.endUsec;
	const qint64 toStart = std::llabs(time - selection.startUsec);
	const qint64 toEnd = std::llabs(time - end);

	if (toStart <= toEnd) {
		if (end - time < kMinSelectionUsec) {
			return;
		}

		selection.startUsec = time;
		selection.endUsec = end;
	} else {
		if (time - selection.startUsec < kMinSelectionUsec) {
			return;
		}

		selection.endUsec = time;
		/* An explicitly placed end stops following the buffer. */
		selectionFollowsLive_ = false;
	}

	update();
	notifySelectionChanged();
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

bool ReplayTimeline::playheadHit(const QPoint &pos) const
{
	if (rangeEnd_ <= rangeStart_) {
		return false;
	}

	const QRect groove = grooveRect();
	const int markTop = groove.bottom() + 1;
	const int markBottom = markTop + kMarkerHeight;
	const int x = positionAtTime(playhead_);
	constexpr int kHitPadding = 3;

	/* The triangle plus a symmetric slop on both axes; outside this box a double
	 * click belongs to the selection gestures. */
	return std::abs(pos.x() - x) <= kMarkHalfWidth + kHitPadding && pos.y() >= markTop - kHitPadding &&
	       pos.y() <= markBottom + kHitPadding;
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
	if (event->button() == Qt::RightButton) {
		positionPressMoved_ = false;
		pressHitMarker_ = false;

		/* Not every platform delivers MouseButtonDblClick for the right button:
		 * the Windows QPA maps WM_RBUTTONDBLCLK to a plain press, so the second
		 * click of a right double click arrives as another MouseButtonPress.
		 * Detect it here as well, otherwise ending a clip would never work. */
		const QPoint pos = event->position().toPoint();
		const qint64 nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
					     std::chrono::steady_clock::now().time_since_epoch())
					     .count();
		const bool doubleClick =
			lastRightPressMs_ != 0 && nowMs - lastRightPressMs_ <= QApplication::doubleClickInterval() &&
			(pos - lastRightPressPos_).manhattanLength() <= QApplication::startDragDistance();
		lastRightPressMs_ = nowMs;
		lastRightPressPos_ = pos;

		if (doubleClick && rangeEnd_ > rangeStart_) {
			lastRightPressMs_ = 0;
			panning_ = false;
			setSelectionEndAt(pos.x());
			event->accept();
			return;
		}

		/* A right press that is not half of a double click turns into a pan:
		 * holding it and dragging sideways shifts the zoomed scale, like
		 * dragging the ruler itself. */
		panning_ = zoomSpan_ > 0;
		panMoved_ = false;
		panAnchorPos_ = pos;
		panAnchorAxisEnd_ = axisEnd();

		event->accept();
		return;
	}

	if (event->button() != Qt::LeftButton) {
		QWidget::mousePressEvent(event);
		return;
	}

	if (rangeEnd_ <= rangeStart_) {
		/* The empty scale has no moment to seek to; keep the press away from the
		 * preview underneath. */
		event->accept();
		return;
	}

	const QPoint pos = event->position().toPoint();
	const qint64 nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				     std::chrono::steady_clock::now().time_since_epoch())
				     .count();
	const bool doubleClick =
		lastLeftPressMs_ != 0 && nowMs - lastLeftPressMs_ <= QApplication::doubleClickInterval() &&
		(pos - lastLeftPressPos_).manhattanLength() <= QApplication::startDragDistance();
	lastLeftPressMs_ = nowMs;
	lastLeftPressPos_ = pos;

	/* Some platforms deliver the second click of a left double click as another
	 * plain press. Undo the seek the first click made, so a double click only
	 * edits the clip and leaves the playhead where it was. */
	if (doubleClick && !(event->modifiers() & Qt::ShiftModifier)) {
		lastLeftPressMs_ = 0;
		positionPressMoved_ = false;
		scrubbing_ = false;
		pressHitMarker_ = playheadHit(pos);
		if (playhead_ != positionBeforePress_) {
			setPlayhead(positionBeforePress_);
			notifyPlayheadChanged();
		}
		update();
		event->accept();
		return;
	}

	hoverIndex_ = -1;
	positionBeforePress_ = playhead_;
	positionPressMoved_ = true;
	pressHitMarker_ = playheadHit(event->pos());

	if (event->modifiers() & Qt::ShiftModifier) {
		/* Shift drags a clip: one that still ends at the live edge moves its start
		 * right away, so a Shift click without a drag works like replay-panel.
		 * Otherwise a fresh clip begins here. */
		draggingSelection_ = true;
		dragAnchor_ = timeAtPosition(event->pos().x());
		positionPressMoved_ = false;
		pressHitMarker_ = false;

		if (selectionFollowsLive_ && !selections_.isEmpty()) {
			ReplaySelection &selection = selections_.last();
			selection.startUsec = std::min(dragAnchor_, rangeEnd_);
			selection.endUsec = rangeEnd_;
			notifySelectionChanged();
		} else {
			selections_.append(ReplaySelection{dragAnchor_, dragAnchor_});
			selectionFollowsLive_ = false;
		}

		update();
		return;
	}

	draggingSelection_ = false;

	if (pressHitMarker_) {
		/* Pressing the playhead itself never moves it; the press only exists so a
		 * double click can act on the marker. */
		positionPressMoved_ = false;
		scrubbing_ = false;
	} else {
		scrubbing_ = true;
		setPlayhead(timeAtPosition(event->pos().x()));
		notifyPlayheadChanged();
	}

	update();
}

void ReplayTimeline::mouseMoveEvent(QMouseEvent *event)
{
	if (panning_) {
		if (!(event->buttons() & Qt::RightButton)) {
			panning_ = false;
			panMoved_ = false;
		} else {
			const int dx = event->pos().x() - panAnchorPos_.x();
			if (!panMoved_ && std::abs(dx) <= QApplication::startDragDistance())
				return;

			panMoved_ = true;
			/* A real drag is never half of a double click. */
			lastRightPressMs_ = 0;
			const qint64 span = axisSpan();
			const int grooveWidth = std::max(1, grooveRect().width());
			const qint64 shift = qint64(dx) * span / grooveWidth;
			/* Dragging right reveals older moments and dragging left the newer
			 * ones; the window stays inside the buffered history. */
			const qint64 lower = std::min(rangeStart_ + span, liveAxisEnd());
			axisEnd_ = std::clamp<qint64>(panAnchorAxisEnd_ - shift, lower, liveAxisEnd());
			setCursor(Qt::ClosedHandCursor);
			update();
			return;
		}
	}

	/* A lost release happens when the buffer stops mid-drag and the dock hides,
	 * so trust the button state rather than the last press. */
	if ((scrubbing_ || draggingSelection_) && !(event->buttons() & Qt::LeftButton)) {
		scrubbing_ = false;
		draggingSelection_ = false;
		trimLastSelection();
		update();
		notifySelectionChanged();
		return;
	}

	if (scrubbing_) {
		setPlayhead(timeAtPosition(event->pos().x()));
		notifyPlayheadChanged();
		return;
	}

	if (draggingSelection_) {
		if (!selections_.isEmpty()) {
			const qint64 time = timeAtPosition(event->pos().x());
			ReplaySelection &selection = selections_.last();

			if (selectionFollowsLive_) {
				selection.startUsec = std::min(time, rangeEnd_);
				selection.endUsec = rangeEnd_;
			} else {
				selection.startUsec = std::min(dragAnchor_, time);
				selection.endUsec = std::max(dragAnchor_, time);
			}

			update();
		}
		return;
	}

	const QRect groove = grooveRect();
	const bool inside = event->pos().x() >= groove.left() && event->pos().x() <= groove.left() + groove.width();
	int hover = -1;
	if (inside && rangeEnd_ > rangeStart_) {
		for (int i = selections_.size() - 1; i >= 0; --i) {
			const int left = positionAtTime(selections_[i].startUsec);
			const int right = positionAtTime(selections_[i].endUsec);
			if (event->pos().x() >= left - 2 && event->pos().x() <= right + 2) {
				hover = i;
				break;
			}
		}
	}

	if (hover != hoverIndex_) {
		hoverIndex_ = hover;
		update();
	}

	setCursor(inside ? Qt::PointingHandCursor : Qt::ArrowCursor);
}

void ReplayTimeline::mouseReleaseEvent(QMouseEvent *event)
{
	if (event->button() == Qt::RightButton) {
		if (panning_) {
			panning_ = false;
			panMoved_ = false;
			setCursor(Qt::PointingHandCursor);
			update();
		}
		QWidget::mouseReleaseEvent(event);
		return;
	}

	if (event->button() != Qt::LeftButton) {
		QWidget::mouseReleaseEvent(event);
		return;
	}

	if (scrubbing_) {
		scrubbing_ = false;
		/* positionPressMoved_ stays set: a double click right after the click
		 * still needs to know the playhead has to be restored. */
		return;
	}

	if (!draggingSelection_) {
		return;
	}

	draggingSelection_ = false;

	if (!selections_.isEmpty()) {
		ReplaySelection &selection = selections_.last();
		selection.startUsec = std::clamp(selection.startUsec, rangeStart_, rangeEnd_);
		selection.endUsec = std::clamp(selection.endUsec, rangeStart_, rangeEnd_);
	}

	/* A Shift click without a drag leaves nothing behind. */
	trimLastSelection();

	update();
	notifySelectionChanged();
}

void ReplayTimeline::mouseDoubleClickEvent(QMouseEvent *event)
{
	if (rangeEnd_ <= rangeStart_) {
		event->accept();
		return;
	}

	const qint64 rawTime = rawTimeAtPosition(event->pos().x());

	/* A right double click ends the clip; it must never be mistaken for a pan. */
	if (event->button() == Qt::RightButton) {
		panning_ = false;
		panMoved_ = false;
	}

	/* The first click of the pair has already seeked; a double click works on the
	 * clip and must not leave the playhead where the click happened. */
	if (positionPressMoved_) {
		positionPressMoved_ = false;
		if (playhead_ != positionBeforePress_) {
			setPlayhead(positionBeforePress_);
			notifyPlayheadChanged();
		}
	}

	const bool hitMarker = event->button() == Qt::LeftButton && (pressHitMarker_ || playheadHit(event->pos()));
	pressHitMarker_ = false;

	if (hitMarker) {
		/* Snapping stays in the dock: it knows how to find the keyframe there. */
		if (onMarkerDoubleClicked_) {
			onMarkerDoubleClicked_(playhead_);
		}
		event->accept();
		return;
	}

	/* The axis reserves room past "now": a double click there drives the live
	 * edge (left) or drops every selection (right). */
	if (rawTime > rangeEnd_) {
		if (event->button() == Qt::LeftButton) {
			if (onGoLive_) {
				onGoLive_();
			}
		} else if (event->button() == Qt::RightButton) {
			clearSelections();
		}
		event->accept();
		return;
	}

	const qint64 time = timeAtPosition(event->pos().x());

	if (event->button() == Qt::LeftButton) {
		/* Start a clip here and let it run to the live edge. A clip that already
		 * runs to that edge is reused, so repeated double clicks do not stack
		 * copies of the same live-following range. */
		if (rangeEnd_ - time < kMinSelectionUsec) {
			event->accept();
			return;
		}

		if (selectionFollowsLive_ && !selections_.isEmpty()) {
			selections_.last() = ReplaySelection{time, rangeEnd_};
		} else {
			selections_.append(ReplaySelection{time, rangeEnd_});
		}
		selectionFollowsLive_ = true;
		update();
		notifySelectionChanged();
	} else if (event->button() == Qt::RightButton) {
		setSelectionEndAt(event->pos().x());
	} else {
		event->accept();
		return;
	}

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
	const QRect groove = grooveRect();
	if (full <= 0 || groove.width() <= 0) {
		event->ignore();
		return;
	}

	/* The cursor is the pivot, the way zooming a waveform works. */
	const int x = std::clamp((int)event->position().x(), groove.left(), groove.left() + groove.width());
	const double ratio = double(x - groove.left()) / double(groove.width());

	const qint64 span = axisSpan();
	const qint64 pivot = axisStart() + qint64(ratio * double(span));
	const double factor = delta > 0 ? 0.75 : 1.35;
	const qint64 lower = std::min(kMinZoomSpan, full);
	const qint64 next = std::clamp<qint64>(qint64(double(span) * factor), lower, full);

	if (next >= full) {
		zoomSpan_ = 0;
		axisEnd_ = liveAxisEnd();
	} else {
		zoomSpan_ = next;
		axisEnd_ = std::clamp(pivot + qint64((1.0 - ratio) * double(next)), rangeStart_, liveAxisEnd());
	}

	update();
	event->accept();
}

void ReplayTimeline::leaveEvent(QEvent *event)
{
	QWidget::leaveEvent(event);

	if (hoverIndex_ >= 0) {
		hoverIndex_ = -1;
		update();
	}
	setCursor(Qt::ArrowCursor);
}
