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

QFont monospaceFont(const QFont &base, qreal pointSize)
{
	QFont font = base;
	font.setStyleHint(QFont::TypeWriter);
	font.setFamilies({"Consolas", "Cascadia Mono", "SF Mono", "Menlo", "DejaVu Sans Mono", "monospace"});
	font.setPointSizeF(pointSize);
	return font;
}

} // namespace

ReplayTimeline::ReplayTimeline(QWidget *parent) : QWidget(parent)
{
	setMinimumHeight(88);
	setMouseTracking(true);
	setCursor(Qt::CrossCursor);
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
	hoverIndex_ = -1;
	update();
	if (onSelectionsChanged_) {
		onSelectionsChanged_();
	}
}

QRect ReplayTimeline::barRect() const
{
	const int barHeight = std::min(34, std::max(20, height() - 44));
	return QRect(4, 10, std::max(1, width() - 8), barHeight);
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
			hoverIndex_ = -1;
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
	const bool enabled = isEnabled();
	const bool hasRange = rangeEnd_ > rangeStart_;

	const QColor accent(242, 121, 61);
	const QColor trackColor = enabled ? QColor(46, 48, 54) : QColor(38, 39, 43);

	QPainterPath trackPath;
	trackPath.addRoundedRect(bar, 8, 8);
	painter.fillPath(trackPath, trackColor);
	painter.setPen(QPen(QColor(255, 255, 255, enabled ? 22 : 12), 1));
	painter.drawPath(trackPath);

	if (!hasRange) {
		painter.setPen(QColor(255, 255, 255, enabled ? 95 : 60));
		painter.drawText(bar, Qt::AlignCenter, timelineText("ReplayPro.NoData"));
		return;
	}

	painter.save();
	painter.setClipPath(trackPath);

	/* Selections are rounded blocks with an index badge. */
	QFont badgeFont = painter.font();
	badgeFont.setBold(true);
	badgeFont.setPointSizeF(9.0);
	const QFont baseFont = painter.font();

	for (int i = 0; i < selections_.size(); ++i) {
		const ReplaySelection &selection = selections_[i];
		const int left = positionAtTime(selection.startUsec);
		const int right = positionAtTime(selection.endUsec);
		const QRect selectionRect(left, bar.top(), std::max(2, right - left), bar.height());

		QPainterPath selectionPath;
		selectionPath.addRoundedRect(selectionRect, 6, 6);

		const bool hovered = i == hoverIndex_;
		const QColor fill(accent.red(), accent.green(), accent.blue(), hovered ? 120 : 78);
		painter.fillPath(selectionPath, fill);
		painter.setPen(QPen(hovered ? accent.lighter(118) : accent, hovered ? 2.0 : 1.5));
		painter.drawPath(selectionPath);

		if (selectionRect.width() >= 26) {
			painter.setFont(badgeFont);
			painter.setPen(QColor(255, 255, 255, 235));
			painter.drawText(selectionRect, Qt::AlignCenter, QString::number(i + 1));
			painter.setFont(baseFont);
		}
	}

	/* Drag preview. */
	if (dragStartX_ >= 0 && dragCurrentX_ >= 0) {
		const int left = std::min(dragStartX_, dragCurrentX_);
		const int right = std::max(dragStartX_, dragCurrentX_);
		QRect previewRect(left, bar.top(), std::max(1, right - left), bar.height());

		QPainterPath previewPath;
		previewPath.addRoundedRect(previewRect, 6, 6);
		painter.fillPath(previewPath, QColor(accent.red(), accent.green(), accent.blue(), 70));
		painter.setPen(QPen(QColor(accent.red(), accent.green(), accent.blue(), 220), 1.5, Qt::DashLine));
		painter.drawPath(previewPath);
	}

	/* Playhead line inside the track. */
	const int playheadX = positionAtTime(playhead_);
	painter.setPen(QPen(QColor(255, 255, 255, 230), 2));
	painter.drawLine(playheadX, bar.top(), playheadX, bar.bottom());

	painter.restore();

	/* Playhead knob sits on the top edge of the track. */
	painter.setPen(QPen(QColor(20, 20, 22, 160), 1));
	painter.setBrush(QColor(255, 255, 255));
	painter.drawEllipse(QPointF(playheadX, bar.top() + 1), 4.5, 4.5);

	/* Time labels underneath the track. */
	QFont labelFont = monospaceFont(painter.font(), 8.6);
	painter.setFont(labelFont);
	painter.setPen(QColor(255, 255, 255, 110));

	const int labelTop = bar.bottom() + 6;
	painter.drawText(QRect(bar.left(), labelTop, 110, 16), Qt::AlignLeft, formatTime(0));
	painter.drawText(QRect(bar.right() - 110, labelTop, 110, 16), Qt::AlignRight,
			 formatTime(rangeEnd_ - rangeStart_));

	const qint64 selectedUsec =
		std::accumulate(selections_.begin(), selections_.end(), qint64(0),
				[](qint64 sum, const ReplaySelection &s) { return sum + (s.endUsec - s.startUsec); });
	if (selectedUsec > 0) {
		painter.setPen(accent.lighter(112));
		painter.drawText(QRect(bar.left(), labelTop, bar.width(), 16), Qt::AlignCenter,
				 timelineText("ReplayPro.Selected").arg(formatTime(selectedUsec)));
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

	hoverIndex_ = -1;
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
	const QRect bar = barRect();

	if (dragStartX_ < 0) {
		int hover = -1;
		if (bar.contains(event->pos()) && rangeEnd_ > rangeStart_) {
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

		if (hover >= 0) {
			setCursor(Qt::PointingHandCursor);
		} else if (bar.contains(event->pos())) {
			setCursor(Qt::CrossCursor);
		} else {
			unsetCursor();
		}
		return;
	}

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

	ReplaySelection selection;
	selection.startUsec = startUsec;
	selection.endUsec = endUsec;
	selections_.append(selection);
	update();
	if (onSelectionsChanged_) {
		onSelectionsChanged_();
	}
}

void ReplayTimeline::leaveEvent(QEvent *event)
{
	QWidget::leaveEvent(event);

	if (hoverIndex_ >= 0) {
		hoverIndex_ = -1;
		update();
	}
	unsetCursor();
}
