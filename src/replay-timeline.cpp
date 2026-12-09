#include "replay-timeline.hpp"

#include <obs-module.h>

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <numeric>

namespace {

QString timelineText(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

QString formatTime(qint64 usec)
{
	if (usec < 0) {
		usec = 0;
	}

	const qint64 totalMs = usec / 1000;
	const qint64 minutes = totalMs / 60000;
	const qint64 seconds = (totalMs / 1000) % 60;
	const qint64 millis = totalMs % 1000;

	return QStringLiteral("%1:%2.%3")
		.arg(minutes, 2, 10, QLatin1Char('0'))
		.arg(seconds, 2, 10, QLatin1Char('0'))
		.arg(millis, 3, 10, QLatin1Char('0'));
}

} // namespace

ReplayTimeline::ReplayTimeline(QWidget *parent) : QWidget(parent)
{
	setMinimumHeight(84);
	setMouseTracking(true);
	setCursor(Qt::IBeamCursor);
}

void ReplayTimeline::setRange(qint64 startUsec, qint64 endUsec)
{
	if (startUsec < 0) {
		startUsec = 0;
	}
	if (endUsec < startUsec) {
		endUsec = startUsec;
	}
	if (rangeStart_ == startUsec && rangeEnd_ == endUsec) {
		return;
	}

	rangeStart_ = startUsec;
	rangeEnd_ = endUsec;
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

void ReplayTimeline::setSelections(const QVector<ReplaySelection> &selections)
{
	selections_ = selections;
	update();
}

void ReplayTimeline::clearSelections()
{
	if (selections_.isEmpty()) {
		return;
	}

	selections_.clear();
	update();
	if (onSelectionsChanged_) {
		onSelectionsChanged_();
	}
}

QRect ReplayTimeline::barRect() const
{
	return QRect(10, 12, std::max(1, width() - 20), std::max(1, height() - 40));
}

qint64 ReplayTimeline::timeAtPosition(int x) const
{
	const QRect bar = barRect();
	const qint64 span = rangeEnd_ - rangeStart_;
	if (span <= 0 || bar.width() <= 0) {
		return rangeStart_;
	}

	const int clamped = std::clamp(x, bar.left(), bar.left() + bar.width());
	const double ratio = double(clamped - bar.left()) / double(bar.width());
	return rangeStart_ + qint64(ratio * double(span));
}

int ReplayTimeline::positionAtTime(qint64 usec) const
{
	const QRect bar = barRect();
	const qint64 span = rangeEnd_ - rangeStart_;
	if (span <= 0) {
		return bar.left();
	}

	const double ratio = double(std::clamp<qint64>(usec, rangeStart_, rangeEnd_) - rangeStart_) / double(span);
	return bar.left() + int(ratio * double(bar.width()));
}

bool ReplayTimeline::removeSelectionContaining(qint64 usec)
{
	for (int i = 0; i < selections_.size(); ++i) {
		if (usec >= selections_[i].startUsec && usec <= selections_[i].endUsec) {
			selections_.removeAt(i);
			update();
			if (onSelectionsChanged_) {
				onSelectionsChanged_();
			}
			return true;
		}
	}

	return false;
}

void ReplayTimeline::paintEvent(QPaintEvent *event)
{
	Q_UNUSED(event);

	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing, true);

	const QRect bar = barRect();
	const bool hasRange = rangeEnd_ > rangeStart_;

	QPainterPath clip;
	clip.addRoundedRect(bar, 5, 5);
	painter.fillPath(clip, QColor(28, 30, 34));

	if (!hasRange) {
		painter.setPen(QColor(140, 140, 140));
		painter.drawText(bar, Qt::AlignCenter, timelineText("ReplayPro.NoData"));
		return;
	}

	painter.save();
	painter.setClipPath(clip);

	/* Selections sit on top of the buffer track. */
	for (int i = 0; i < selections_.size(); ++i) {
		const ReplaySelection &selection = selections_[i];
		const int left = positionAtTime(selection.startUsec);
		const int right = positionAtTime(selection.endUsec);
		QRect selectionRect(left, bar.top(), std::max(2, right - left), bar.height());
		const QColor color = (i % 2 == 0) ? QColor(64, 158, 255, 190) : QColor(255, 159, 64, 190);
		painter.fillRect(selectionRect, color);
	}

	/* Playhead. */
	const int playheadX = positionAtTime(playhead_);
	painter.setPen(QPen(QColor(255, 255, 255), 2));
	painter.drawLine(playheadX, bar.top(), playheadX, bar.bottom());

	painter.restore();

	/* Time labels underneath the track. */
	painter.setPen(QColor(180, 180, 180));
	const int labelTop = bar.bottom() + 4;
	painter.drawText(QRect(bar.left(), labelTop, 120, 16), Qt::AlignLeft, formatTime(rangeStart_));
	painter.drawText(QRect(bar.right() - 120, labelTop, 120, 16), Qt::AlignRight, formatTime(rangeEnd_));

	const qint64 selectedUsec =
		std::accumulate(selections_.begin(), selections_.end(), qint64(0),
				[](qint64 sum, const ReplaySelection &s) { return sum + (s.endUsec - s.startUsec); });
	if (selectedUsec > 0) {
		painter.setPen(QColor(64, 158, 255));
		painter.drawText(QRect(bar.left(), labelTop, bar.width(), 16), Qt::AlignCenter,
				 timelineText("ReplayPro.Selected").arg(formatTime(selectedUsec)));
	}

	/* Drag preview. */
	if (dragStartX_ >= 0 && dragCurrentX_ >= 0) {
		const int left = std::min(dragStartX_, dragCurrentX_);
		const int right = std::max(dragStartX_, dragCurrentX_);
		painter.setPen(QPen(QColor(255, 255, 255, 160), 1, Qt::DashLine));
		painter.setBrush(QColor(255, 255, 255, 40));
		painter.drawRect(QRect(left, bar.top(), std::max(1, right - left), bar.height()));
	}
}

void ReplayTimeline::mousePressEvent(QMouseEvent *event)
{
	if (event->button() != Qt::LeftButton || rangeEnd_ <= rangeStart_) {
		return;
	}

	const QRect bar = barRect();
	if (!bar.contains(event->pos())) {
		return;
	}

	dragStartX_ = std::clamp(event->pos().x(), bar.left(), bar.left() + bar.width());
	dragCurrentX_ = dragStartX_;
	update();

	setPlayhead(timeAtPosition(dragStartX_));
	if (onPlayheadChanged_) {
		onPlayheadChanged_(playhead_);
	}
}

void ReplayTimeline::mouseMoveEvent(QMouseEvent *event)
{
	if (dragStartX_ < 0) {
		return;
	}

	const QRect bar = barRect();
	dragCurrentX_ = std::clamp(event->pos().x(), bar.left(), bar.left() + bar.width());
	update();
}

void ReplayTimeline::mouseReleaseEvent(QMouseEvent *event)
{
	if (event->button() != Qt::LeftButton || dragStartX_ < 0) {
		return;
	}

	const int startX = dragStartX_;
	const int endX = dragCurrentX_;
	dragStartX_ = -1;
	dragCurrentX_ = -1;
	update();

	/* A small movement is a click: use it to drop a selection under the cursor. */
	if (std::abs(endX - startX) < 4) {
		const qint64 usec = timeAtPosition(endX);
		removeSelectionContaining(usec);
		setPlayhead(usec);
		if (onPlayheadChanged_) {
			onPlayheadChanged_(playhead_);
		}
		return;
	}

	const qint64 startUsec = std::min(timeAtPosition(startX), timeAtPosition(endX));
	const qint64 endUsec = std::max(timeAtPosition(startX), timeAtPosition(endX));
	if (endUsec - startUsec < 100000) {
		return;
	}

	selections_.append({startUsec, endUsec});
	update();
	if (onSelectionsChanged_) {
		onSelectionsChanged_();
	}
}
