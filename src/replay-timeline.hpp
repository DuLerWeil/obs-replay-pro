#pragma once

#include <QColor>
#include <QVector>
#include <QWidget>

#include <functional>

class QPainter;

/* A range on the replay timeline, expressed in the cache's microsecond clock. */
struct ReplaySelection {
	qint64 startUsec = 0;
	qint64 endUsec = 0;
};

/* Interactive timeline used by the replay dock. It draws the configured cache
 * window with a ruler anchored on the live edge, the playhead and every
 * selection. Dragging seeks, Shift+drag shapes a selection and the wheel zooms,
 * following the gesture model of the replay panel's timeline. */
class ReplayTimeline : public QWidget {
public:
	explicit ReplayTimeline(QWidget *parent = nullptr);

	void setRange(qint64 startUsec, qint64 endUsec);
	void setPlayhead(qint64 usec);
	/* The cache duration from the output settings; the axis keeps this length
	 * instead of rescaling with every buffered frame. */
	void setMaxDuration(qint64 usec);
	void resetZoom();

	const QVector<ReplaySelection> &selections() const { return selections_; }
	void setSelections(const QVector<ReplaySelection> &selections);
	void clearSelections();
	void removeSelection(int index);
	/* Every selection keeps a stable colour of its own, shared by the axis band
	 * and the entry in the dock's list. */
	QColor selectionColor(int index) const;
	/* The selection drawn with an emphasis outline, driven by the list's current
	 * row. -1 means none. */
	void setHighlightedSelection(int index);
	int highlightedSelection() const { return highlightedIndex_; }
	/* Snaps the nearest end of the last selection to the given time, the way a
	 * double click on the playhead marker works in the replay panel. */
	void moveSelectionEndpoint(qint64 usec);

	void setOnSelectionsChanged(std::function<void()> callback) { onSelectionsChanged_ = std::move(callback); }
	void setOnPlayheadChanged(std::function<void(qint64)> callback) { onPlayheadChanged_ = std::move(callback); }
	void setOnGoLive(std::function<void()> callback) { onGoLive_ = std::move(callback); }
	void setOnMarkerDoubleClicked(std::function<void(qint64)> callback)
	{
		onMarkerDoubleClicked_ = std::move(callback);
	}

	QSize sizeHint() const override;

protected:
	void changeEvent(QEvent *event) override;
	void paintEvent(QPaintEvent *event) override;
	void mousePressEvent(QMouseEvent *event) override;
	void mouseMoveEvent(QMouseEvent *event) override;
	void mouseReleaseEvent(QMouseEvent *event) override;
	void mouseDoubleClickEvent(QMouseEvent *event) override;
	void wheelEvent(QWheelEvent *event) override;
	void leaveEvent(QEvent *event) override;

private:
	int axisY() const;
	int preferredHeight() const;
	qint64 fullAxisSpan() const;
	qint64 axisLead() const;
	qint64 axisSpan() const;
	qint64 liveAxisEnd() const;
	qint64 axisEnd() const;
	qint64 axisStart() const;
	QRect grooveRect() const;
	void clampZoom();
	void drawRuler(QPainter &painter, int left, int width, int axisLine) const;

	qint64 rawTimeAtPosition(int x) const;
	qint64 timeAtPosition(int x) const;
	int positionAtTime(qint64 usec) const;
	bool playheadHit(const QPoint &pos) const;
	void notifySelectionChanged();
	void notifyPlayheadChanged();
	void updateLiveSelection();
	void trimLastSelection();
	/* Ends the clip under the cursor (or starts one from the buffer's beginning)
	 * at the moment the given x maps to. Shared by the double-click event and the
	 * press-based double-click detection. */
	void setSelectionEndAt(int x);

	qint64 rangeStart_ = 0;
	qint64 rangeEnd_ = 0;
	qint64 playhead_ = 0;
	qint64 maxDuration_ = 0;
	qint64 zoomSpan_ = 0;
	qint64 axisEnd_ = 0;
	QVector<ReplaySelection> selections_;

	int hoverIndex_ = -1;
	int highlightedIndex_ = -1;
	bool scrubbing_ = false;
	bool draggingSelection_ = false;
	bool selectionFollowsLive_ = false;
	bool pressHitMarker_ = false;
	/* Right-button drag pans the zoomed scale sideways. */
	bool panning_ = false;
	bool panMoved_ = false;
	QPoint panAnchorPos_;
	qint64 panAnchorAxisEnd_ = 0;
	qint64 dragAnchor_ = 0;
	qint64 positionBeforePress_ = 0;
	bool positionPressMoved_ = false;
	qint64 lastLiveEmitMs_ = 0;
	qint64 lastRightPressMs_ = 0;
	QPoint lastRightPressPos_;
	qint64 lastLeftPressMs_ = 0;
	QPoint lastLeftPressPos_;

	std::function<void()> onSelectionsChanged_;
	std::function<void(qint64)> onPlayheadChanged_;
	std::function<void()> onGoLive_;
	std::function<void(qint64)> onMarkerDoubleClicked_;
};
