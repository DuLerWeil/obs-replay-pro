#pragma once

#include <QColor>
#include <QVector>
#include <QWidget>

#include <functional>

class QPainter;
class QMouseEvent;
class QWheelEvent;

struct replay_core_timeline_effects;
struct replay_core_timeline_event;

/* A range on the replay timeline, expressed in the cache's microsecond clock. */
struct ReplaySelection {
	qint64 startUsec = 0;
	qint64 endUsec = 0;
};

/* Interactive timeline used by the replay dock. It draws the configured cache
 * window with a ruler anchored on the live edge, the playhead and every
 * selection. The interaction model itself lives in the Go core, so gestures can
 * be changed and rebuilt without touching this shell: every event is forwarded
 * as data and the resulting state is mirrored back for painting. */
class ReplayTimeline : public QWidget {
public:
	explicit ReplayTimeline(QWidget *parent = nullptr);
	~ReplayTimeline() override;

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
	/* Handle of the Go model, shared with the dock that orchestrates this
	 * widget. */
	void *coreModel() const { return model_; }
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
	void drawRuler(QPainter &painter, int left, int width, int axisLine) const;
	int positionAtTime(qint64 usec) const;

	/* Pulls the paint-side mirror back from the core after a call. */
	void refreshFromModel();
	/* Repaints, updates the cursor and turns the core's flags into the widget's
	 * callbacks. */
	void applyEffects(const replay_core_timeline_effects &effects);
	struct replay_core_timeline_event buildEvent(const QMouseEvent *event) const;
	void notifySelectionChanged();
	void notifyPlayheadChanged();

	void *model_ = nullptr;

	/* Mirror of the core state, refreshed by refreshFromModel(). Painting and
	 * the ruler keep working on plain members. */
	qint64 rangeStart_ = 0;
	qint64 rangeEnd_ = 0;
	qint64 playhead_ = 0;
	qint64 maxDuration_ = 0;
	qint64 zoomSpan_ = 0;
	qint64 axisEnd_ = 0;
	QVector<ReplaySelection> selections_;

	int hoverIndex_ = -1;
	int highlightedIndex_ = -1;

	std::function<void()> onSelectionsChanged_;
	std::function<void(qint64)> onPlayheadChanged_;
	std::function<void()> onGoLive_;
	std::function<void(qint64)> onMarkerDoubleClicked_;
};
