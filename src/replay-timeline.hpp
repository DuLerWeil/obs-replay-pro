#pragma once

#include <QVector>
#include <QWidget>

#include <functional>

class QPainter;

/* A range on the replay timeline, expressed in the cache's microsecond clock. */
struct ReplaySelection {
	qint64 startUsec = 0;
	qint64 endUsec = 0;
};

/* Interactive timeline used by the replay dock. It draws the currently buffered
 * window, the playhead and every selection, and lets the user drag out new
 * selections or click an existing one to remove it. */
class ReplayTimeline : public QWidget {
public:
	explicit ReplayTimeline(QWidget *parent = nullptr);

	void setRange(qint64 startUsec, qint64 endUsec);
	void setPlayhead(qint64 usec);

	const QVector<ReplaySelection> &selections() const { return selections_; }
	void setSelections(const QVector<ReplaySelection> &selections);
	void clearSelections();

	void setOnSelectionsChanged(std::function<void()> callback) { onSelectionsChanged_ = std::move(callback); }
	void setOnPlayheadChanged(std::function<void(qint64)> callback) { onPlayheadChanged_ = std::move(callback); }

	QSize sizeHint() const override;

protected:
	void changeEvent(QEvent *event) override;
	void paintEvent(QPaintEvent *event) override;
	void mousePressEvent(QMouseEvent *event) override;
	void mouseMoveEvent(QMouseEvent *event) override;
	void mouseReleaseEvent(QMouseEvent *event) override;
	void leaveEvent(QEvent *event) override;

private:
	int axisY() const;
	int preferredHeight() const;
	qint64 axisLead() const;
	qint64 axisSpan() const;
	qint64 axisEnd() const;
	QRect grooveRect() const;
	void drawRuler(QPainter &painter, int left, int width, int axisLine) const;

	qint64 timeAtPosition(int x) const;
	int positionAtTime(qint64 usec) const;
	bool removeSelectionContaining(qint64 usec);

	qint64 rangeStart_ = 0;
	qint64 rangeEnd_ = 0;
	qint64 playhead_ = 0;
	QVector<ReplaySelection> selections_;

	int dragStartX_ = -1;
	int dragCurrentX_ = -1;
	int hoverIndex_ = -1;

	std::function<void()> onSelectionsChanged_;
	std::function<void(qint64)> onPlayheadChanged_;
};
