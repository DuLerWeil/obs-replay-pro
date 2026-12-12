#include "replay-dock.h"

#include "core-bridge.h"
#include "replay-interface.h"
#include "replay-timeline.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <util/bmem.h>
#include <util/config-file.h>
#include <util/platform.h>

#include <QDir>
#include <QEvent>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLinearGradient>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QStandardPaths>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

namespace {

const char *const kOutputId = "obs_replay_pro";
const char *const kOutputName = "OBS Replay Pro";
const char *const kDockId = "obs-replay-pro";

/* Right-aligned delete glyph drawn on every selection row. */
constexpr int kSelectionDeleteWidth = 20;

class SelectionRowDelegate : public QStyledItemDelegate {
public:
	using QStyledItemDelegate::QStyledItemDelegate;

	static bool hitsDelete(const QRect &row, const QPoint &pos)
	{
		return pos.x() >= row.right() - kSelectionDeleteWidth + 1;
	}

	void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
	{
		QStyledItemDelegate::paint(painter, option, index);

		/* The "no selections" placeholder is not selectable and gets no
		 * delete affordance. */
		if (!(index.flags() & Qt::ItemIsSelectable))
			return;

		const QRect hit(option.rect.right() - kSelectionDeleteWidth + 1, option.rect.top(),
				kSelectionDeleteWidth, option.rect.height());
		QFont glyph = option.font;
		glyph.setPixelSize(10);
		glyph.setBold(true);

		painter->save();
		painter->setRenderHint(QPainter::Antialiasing, true);
		painter->setFont(glyph);
		painter->setPen(QColor(255, 255, 255, (option.state & QStyle::State_Selected) ? 220 : 110));
		painter->drawText(hit, Qt::AlignCenter, QStringLiteral("\u2715"));
		painter->restore();
	}
};

/* Hotkeys registered by the OBS frontend for the native replay buffer. */
const char *const kNativeReplayStartHotkey = "OBSBasic.StartReplayBuffer";
const char *const kNativeReplayStopHotkey = "OBSBasic.StopReplayBuffer";

void syncHotkeyBindings();

/* Start and stop are mirrored separately: pressing the native start hotkey
 * starts the plugin buffer and the native stop hotkey stops it, instead of
 * both keys toggling the same state. */
void startBufferHotkey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed);
void stopBufferHotkey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed);

/* The native replay buffer duration configured in the active profile. This
 * plugin uses it verbatim as its own maximum cache time. */
int nativeReplayBufferTimeSec()
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return 60;

	const char *mode = config_get_string(config, "Output", "Mode");
	const bool advanced = mode && strcmp(mode, "Advanced") == 0;
	int seconds = config_get_int(config, advanced ? "AdvOut" : "SimpleOutput", "RecRBTime");
	if (seconds <= 0)
		seconds = config_get_int(config, advanced ? "SimpleOutput" : "AdvOut", "RecRBTime");
	if (seconds <= 0)
		seconds = 60;

	return std::clamp(seconds, 1, 24 * 60 * 60);
}

/* The mixer tracks OBS itself records with, as a bit mask where bit i selects
 * mixer track i. The replay output carries as many audio tracks as the OBS
 * recording settings so an exported file keeps the same track layout. */
static int nativeRecordTracksMask()
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return 1;

	const char *mode = config_get_string(config, "Output", "Mode");
	const bool advanced = mode && strcmp(mode, "Advanced") == 0;

	int tracks;
	if (advanced) {
		/* The plugin always writes MP4, so the FLV-only "FLVTrack" key is
		 * not consulted; the "TrackIndex" fallback mirrors AdvancedOutput. */
		tracks = config_get_int(config, "AdvOut", "RecTracks");
		if (tracks == 0)
			tracks = config_get_int(config, "AdvOut", "TrackIndex");
	} else {
		const char *quality = config_get_string(config, "SimpleOutput", "RecQuality");
		/* Simple mode records the streaming mix as a single track. */
		if (quality && strcmp(quality, "Stream") == 0)
			tracks = 1;
		else
			tracks = config_get_int(config, "SimpleOutput", "RecTracks");
	}

	/* A legacy profile may select no track at all; never export a silent file. */
	if (tracks == 0)
		tracks = 1;

	return tracks;
}

/* The bitrate OBS uses for the given mixer track, in kbps. */
static int nativeRecordAudioBitrateKbps(int track)
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return 160;

	const char *mode = config_get_string(config, "Output", "Mode");
	const bool advanced = mode && strcmp(mode, "Advanced") == 0;

	int bitrate;
	if (advanced) {
		const std::string key = "Track" + std::to_string(track + 1) + "Bitrate";
		bitrate = config_get_int(config, "AdvOut", key.c_str());
	} else {
		bitrate = config_get_int(config, "SimpleOutput", "ABitrate");
	}

	return bitrate > 0 ? bitrate : 160;
}

/* The folder the native recording output writes to. Exports land there too, so
 * the plugin never invents a directory of its own. */
QString nativeRecordOutputPath()
{
	char *path = obs_frontend_get_current_record_output_path();
	QString result = QString::fromUtf8(path ? path : "");
	bfree(path);

	if (result.isEmpty()) {
		result = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
		if (result.isEmpty())
			result = QDir::homePath();
	}

	return result;
}

QString T(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

QString formatDuration(qint64 usec)
{
	if (usec < 0)
		usec = 0;

	const qint64 totalMs = usec / 1000;
	const qint64 ms = totalMs % 1000;
	const qint64 totalSec = totalMs / 1000;
	const qint64 sec = totalSec % 60;
	const qint64 totalMin = totalSec / 60;
	const qint64 min = totalMin % 60;
	const qint64 hour = totalMin / 60;
	const QChar zero('0');

	if (hour > 0) {
		return QString("%1:%2:%3.%4")
			.arg(hour, 2, 10, zero)
			.arg(min, 2, 10, zero)
			.arg(sec, 2, 10, zero)
			.arg(ms, 3, 10, zero);
	}

	return QString("%1:%2.%3").arg(min, 2, 10, zero).arg(sec, 2, 10, zero).arg(ms, 3, 10, zero);
}

/* Wall clocks handed to the core, which owns the playback schedule and the
 * preview throttle. */
qint64 nowMs()
{
	return (qint64)(os_gettime_ns() / 1000000);
}

int64_t nowNs()
{
	return (int64_t)os_gettime_ns();
}

/* The replay panel's own artwork, packed with the plugin, so the transport and
 * save actions look like the panel this dock extends. */
QIcon replayIcon(const char *name)
{
	const QString theme = obs_frontend_is_theme_dark() ? QStringLiteral("dark") : QStringLiteral("light");
	return QIcon(QStringLiteral(":/replay-pro/icons/%1/%2.svg").arg(theme, QString::fromUtf8(name)));
}

QString exportErrorText(int error)
{
	switch (error) {
	case REPLAY_EXPORT_ERR_INVALID:
		return T("ReplayPro.ExportInvalid");
	case REPLAY_EXPORT_ERR_BUSY:
		return T("ReplayPro.ExportBusy");
	case REPLAY_EXPORT_ERR_INACTIVE:
		return T("ReplayPro.ExportInactive");
	case REPLAY_EXPORT_ERR_WRITE:
	default:
		return T("ReplayPro.ExportFailed");
	}
}

bool callFrameCopy(obs_output_t *output, uint64_t requestId, void *dst, size_t capacity, int *status,
		   int *width, int *height, size_t *size)
{
	uint8_t stack[1024];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "request_id", (long long)requestId);
	calldata_set_int(&cd, "capacity", (long long)capacity);
	calldata_set_ptr(&cd, "dst", dst);
	proc_handler_call(obs_output_get_proc_handler(output), REPLAY_PROC_COPY_FULL_FRAME, &cd);

	*status = (int)calldata_int(&cd, "status");
	*width = (int)calldata_int(&cd, "width");
	*height = (int)calldata_int(&cd, "height");
	*size = (size_t)calldata_int(&cd, "size");
	const bool ready = *status == REPLAY_FRAME_READY;

	calldata_free(&cd);
	return ready;
}

bool callNextPlaybackFrame(obs_output_t *output, void *dst, size_t capacity, int64_t targetUsec, int *status,
			   int *width, int *height, size_t *size, int64_t *dtsUsec)
{
	uint8_t stack[1024];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "capacity", (long long)capacity);
	calldata_set_ptr(&cd, "dst", dst);
	calldata_set_int(&cd, "target_usec", targetUsec);
	proc_handler_call(obs_output_get_proc_handler(output), REPLAY_PROC_PLAYER_NEXT_FRAME, &cd);

	*status = (int)calldata_int(&cd, "status");
	*width = (int)calldata_int(&cd, "width");
	*height = (int)calldata_int(&cd, "height");
	*size = (size_t)calldata_int(&cd, "size");
	*dtsUsec = (int64_t)calldata_int(&cd, "dts_usec");
	const bool ready = *status == REPLAY_PLAYBACK_READY;

	calldata_free(&cd);
	return ready;
}

/* Draws the last decoded RGBA frame, scaled to fit while keeping the aspect
 * ratio. A plain QWidget is used so the dock does not need Qt's moc. */
class ReplayPreview : public QWidget {
public:
	explicit ReplayPreview(QWidget *parent = nullptr) : QWidget(parent)
	{
		setMinimumHeight(180);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	}

	void setImage(const QImage &image)
	{
		image_ = image;
		update();
	}

	void clearImage()
	{
		image_ = QImage();
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter painter(this);
		painter.setRenderHint(QPainter::Antialiasing, true);

		const QRectF bounds = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
		QPainterPath clip;
		clip.addRoundedRect(bounds, 4, 4);

		QLinearGradient backdrop(bounds.topLeft(), bounds.bottomRight());
		backdrop.setColorAt(0.0, QColor(28, 29, 33));
		backdrop.setColorAt(1.0, QColor(14, 14, 16));
		painter.fillPath(clip, backdrop);
		painter.setPen(QPen(QColor(255, 255, 255, 22), 1));
		painter.drawPath(clip);

		if (image_.isNull()) {
			painter.setPen(QColor(255, 255, 255, 88));
			painter.drawText(rect(), Qt::AlignCenter, T("ReplayPro.PreviewPlaceholder"));
			return;
		}

		const QSize target = image_.size().scaled(size(), Qt::KeepAspectRatio);
		const QRect dst((width() - target.width()) / 2, (height() - target.height()) / 2, target.width(),
				target.height());

		painter.save();
		painter.setClipPath(clip);
		painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
		painter.drawImage(dst, image_);
		painter.restore();
	}

private:
	QImage image_;
};

/* The buffer state light. It is painted as a true circle instead of a
 * stylesheet rounded rectangle, which degrades into a polygon at this size. */
class PowerLightButton : public QToolButton {
public:
	explicit PowerLightButton(QWidget *parent = nullptr) : QToolButton(parent)
	{
		setFixedSize(18, 18);
		setCursor(Qt::PointingHandCursor);
		setFocusPolicy(Qt::NoFocus);
	}

	void setActive(bool active)
	{
		if (active_ == active)
			return;

		active_ = active;
		update();
	}

	bool isActive() const { return active_; }

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter painter(this);
		painter.setRenderHint(QPainter::Antialiasing, true);

		const QRectF circle = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
		const QColor fill = active_ ? QColor(50, 215, 75) : QColor(255, 69, 58);
		const int ringAlpha = underMouse() ? 180 : 70;
		const QColor ring = active_ ? QColor(50, 215, 75, ringAlpha) : QColor(255, 255, 255, ringAlpha);

		painter.setPen(QPen(ring, 2));
		painter.setBrush(fill);
		painter.drawEllipse(circle);
	}

private:
	bool active_ = false;
};

} // namespace

class ReplayDock : public QWidget {
public:
	explicit ReplayDock(QWidget *parent = nullptr);
	~ReplayDock() override;

	void toggleBuffer();
	bool isBufferActive() const { return output_ && obs_output_active(output_); }
	void startBuffer();
	void stopBuffer();
	void saveReplay();

protected:
	bool eventFilter(QObject *watched, QEvent *event) override;

private:
	void buildUi();
	void ensureOutput();
	void bindEncoders();
	void syncMaxTime();
	void syncOutputPath();
	void loadDockState();
	void saveDockState();
	void setPanelCollapsed(bool collapsed);
	void positionFloatingControls();
	void togglePlayback();
	void stopPlayback();

	void onTimer();
	void refreshBufferState();
	void pollExportStatus();
	void updatePreviewFrame();
	void advancePlayback();
	void seekTo(qint64 usec);
	void scrubTo(qint64 usec);
	void goLive();
	void alignSelectionToPlayhead(qint64 usec);
	void exportSelections(int mode);
	void exportAll();
	void exportRanges(const std::vector<int64_t> &ranges, int mode);
	void seekToKeyframe(bool forward);
	void rebuildSelectionList();
	void deleteSelectedSelection();
	void deleteSelectionAt(int row);
	void updateControls();
	void showExportError(int error);

	/* The panel state itself lives in the Go core; these helpers fold one call's
	 * effects into the widgets and into libobs. */
	replay_core_dock_state dockSnapshot() const;
	void applyModelEffects(const replay_core_dock_effects &effects);
	void sendPlayerStop();
	void startPlaybackSession(int64_t startUsec);
	void requestPreviewFrame(int64_t usec, uint64_t requestId);
	void applyExportStatusText();
	std::vector<int64_t> collectExportRanges(bool all) const;

	ReplayPreview *preview_ = nullptr;
	ReplayTimeline *timeline_ = nullptr;
	QLabel *selectionTitle_ = nullptr;
	QLabel *exportStatusLabel_ = nullptr;
	QToolButton *panelToggleButton_ = nullptr;
	QFrame *selectionPanel_ = nullptr;
	PowerLightButton *powerButton_ = nullptr;
	QToolButton *playButton_ = nullptr;
	QToolButton *prevKeyframeButton_ = nullptr;
	QToolButton *nextKeyframeButton_ = nullptr;
	QPushButton *clearButton_ = nullptr;
	QToolButton *exportSeparateButton_ = nullptr;
	QToolButton *exportMergeButton_ = nullptr;
	QToolButton *exportAllButton_ = nullptr;
	QListWidget *selectionList_ = nullptr;
	QTimer *timer_ = nullptr;

	obs_output_t *output_ = nullptr;
	obs_encoder_t *videoEncoder_ = nullptr;
	obs_encoder_t *audioEncoders_[MAX_AUDIO_MIXES] = {};

	/* Handle of the Go dock model that owns the panel state. */
	void *model_ = nullptr;
	/* Ticket of the preview decode in flight, handed back by the core. */
	uint64_t previewRequestId_ = 0;

	bool panelCollapsed_ = false;
	int hotkeySyncTicks_ = 0;
	int maxTimeSec_ = -1;
	QString outputPath_;
};

ReplayDock::ReplayDock(QWidget *parent) : QWidget(parent)
{
	buildUi();

	/* The dock orchestrates the timeline, so its model is created once the
	 * widget's own model exists. */
	model_ = replay_core_dock_create(timeline_->coreModel());

	syncMaxTime();
	loadDockState();

	timer_ = new QTimer(this);
	connect(timer_, &QTimer::timeout, this, [this]() { onTimer(); });
	timer_->start(50);

	rebuildSelectionList();
	updateControls();
	refreshBufferState();
}

ReplayDock::~ReplayDock()
{
	if (timer_)
		timer_->stop();

	if (output_) {
		if (dockSnapshot().playing) {
			uint8_t stack[512];
			calldata_t cd;
			calldata_init_fixed(&cd, stack, sizeof(stack));
			proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_PLAYER_STOP, &cd);
			calldata_free(&cd);
		}

		obs_output_stop(output_);
		obs_output_release(output_);
		output_ = nullptr;
	}

	if (videoEncoder_) {
		obs_encoder_release(videoEncoder_);
		videoEncoder_ = nullptr;
	}
	for (int i = 0; i < MAX_AUDIO_MIXES; i++) {
		if (audioEncoders_[i]) {
			obs_encoder_release(audioEncoders_[i]);
			audioEncoders_[i] = nullptr;
		}
	}

	/* The dock never outlives the timeline it reads selections from. */
	if (model_) {
		replay_core_dock_destroy(model_);
		model_ = nullptr;
	}
}

void ReplayDock::buildUi()
{
	setObjectName("ReplayRoot");
	setMinimumWidth(400);
	setStyleSheet(QStringLiteral(R"(
		QLabel#SectionTitle {
			color: rgba(255, 255, 255, 120);
			font-size: 12px;
			font-weight: 600;
		}
		QLabel#Muted {
			color: rgba(255, 255, 255, 105);
			font-size: 11px;
		}
		QFrame#Card {
			background: rgba(255, 255, 255, 9);
			border: 1px solid rgba(255, 255, 255, 18);
			border-radius: 4px;
		}
		QPushButton {
			background: rgba(255, 255, 255, 20);
			border: 1px solid rgba(255, 255, 255, 26);
			border-radius: 4px;
			padding: 6px 14px;
			color: #e9e9ec;
			font-size: 12px;
		}
		QPushButton:hover {
			background: rgba(255, 255, 255, 33);
		}
		QPushButton:pressed {
			background: rgba(255, 255, 255, 13);
		}
		QPushButton:disabled {
			background: rgba(255, 255, 255, 8);
			border-color: rgba(255, 255, 255, 13);
			color: rgba(255, 255, 255, 71);
		}
		QToolButton#FloatButton {
			background: rgba(0, 0, 0, 115);
			border: 1px solid rgba(255, 255, 255, 46);
			border-radius: 4px;
		}
		QToolButton#FloatButton:hover {
			background: rgba(0, 0, 0, 165);
			border-color: rgba(255, 255, 255, 105);
		}
		QToolButton#FloatButton:pressed {
			background: rgba(242, 121, 61, 115);
			border-color: rgba(242, 121, 61, 175);
		}
		QPushButton#LinkButton {
			background: transparent;
			border: none;
			padding: 2px 4px;
			color: rgba(255, 255, 255, 115);
			font-size: 12px;
			font-weight: 600;
		}
		QPushButton#LinkButton:hover {
			background: transparent;
			color: #ff9c66;
		}
		QPushButton#LinkButton:disabled {
			background: transparent;
			color: rgba(255, 255, 255, 45);
		}
		QToolButton#PlayButton {
			background: rgba(255, 255, 255, 23);
			border: 1px solid rgba(255, 255, 255, 26);
			border-radius: 4px;
		}
		QToolButton#PlayButton:hover {
			background: rgba(255, 255, 255, 41);
		}
		QToolButton#PlayButton:pressed {
			background: rgba(242, 121, 61, 89);
			border-color: rgba(242, 121, 61, 140);
		}
		QToolButton#PlayButton:disabled {
			background: rgba(255, 255, 255, 10);
			border-color: rgba(255, 255, 255, 13);
		}
		QToolButton#TransportButton {
			background: rgba(255, 255, 255, 20);
			border: 1px solid rgba(255, 255, 255, 26);
			border-radius: 4px;
		}
		QToolButton#TransportButton:hover {
			background: rgba(255, 255, 255, 38);
		}
		QToolButton#TransportButton:pressed {
			background: rgba(242, 121, 61, 89);
			border-color: rgba(242, 121, 61, 140);
		}
		QToolButton#TransportButton:disabled {
			background: rgba(255, 255, 255, 10);
			border-color: rgba(255, 255, 255, 13);
		}
		QListWidget {
			background: transparent;
			border: none;
			outline: none;
		}
		QListWidget::item {
			background: rgba(255, 255, 255, 12);
			border: 1px solid rgba(255, 255, 255, 16);
			border-radius: 3px;
			padding: 2px 5px;
			margin: 1px 0px;
			color: #dcdce0;
			font-size: 10px;
		}
		QListWidget::item:selected {
			background: rgba(242, 121, 61, 70);
			border-color: rgba(242, 121, 61, 150);
			color: #ffffff;
		}
		QScrollBar:vertical {
			background: transparent;
			width: 6px;
			margin: 2px 0px;
		}
		QScrollBar::handle:vertical {
			background: rgba(255, 255, 255, 48);
			border-radius: 3px;
			min-height: 20px;
		}
		QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {
			height: 0px;
		}
		QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
			background: transparent;
		}
	)"));

	auto *root = new QVBoxLayout(this);
	root->setContentsMargins(14, 12, 14, 12);
	root->setSpacing(10);

	/* Preview on the left, selections panel on the right. The power light and the
	 * panel toggle float over the top corners of the picture instead of taking a
	 * row of their own. */
	auto *bodyRow = new QHBoxLayout();
	bodyRow->setSpacing(10);

	preview_ = new ReplayPreview(this);
	preview_->setMinimumHeight(160);
	preview_->setMinimumWidth(220);
	preview_->installEventFilter(this);
	bodyRow->addWidget(preview_, 1);
	root->addLayout(bodyRow, 1);

	powerButton_ = new PowerLightButton(preview_);
	powerButton_->raise();

	panelToggleButton_ = new QToolButton(preview_);
	panelToggleButton_->setObjectName("FloatButton");
	panelToggleButton_->setFixedSize(26, 26);
	panelToggleButton_->setIconSize(QSize(16, 16));
	panelToggleButton_->setCursor(Qt::PointingHandCursor);
	panelToggleButton_->setFocusPolicy(Qt::NoFocus);
	panelToggleButton_->setToolTip(T("ReplayPro.ToggleSelections"));
	panelToggleButton_->raise();

	/* Timeline card: the axis keeps its ruler and markers, with the transport
	 * buttons on a compact icon row underneath it. */
	auto *timelineCard = new QFrame(this);
	timelineCard->setObjectName("Card");
	auto *timelineLayout = new QVBoxLayout(timelineCard);
	timelineLayout->setContentsMargins(10, 8, 10, 8);
	timelineLayout->setSpacing(6);

	timeline_ = new ReplayTimeline(timelineCard);
	timelineLayout->addWidget(timeline_);

	auto makeIconButton = [](QWidget *parent, const char *icon, const QString &tip, int size) {
		auto *button = new QToolButton(parent);
		button->setObjectName(size >= 32 ? "PlayButton" : "TransportButton");
		button->setFixedSize(size, size);
		/* The artwork is authored on a 16px grid; rendering it at exactly that
		 * size keeps the outlines crisp instead of resampling them down. */
		button->setIconSize(QSize(16, 16));
		button->setIcon(replayIcon(icon));
		button->setCursor(Qt::PointingHandCursor);
		button->setFocusPolicy(Qt::NoFocus);
		button->setToolTip(tip);
		return button;
	};

	auto *timelineControls = new QHBoxLayout();
	timelineControls->setSpacing(6);
	timelineControls->addStretch(1);

	prevKeyframeButton_ = makeIconButton(timelineCard, "media_previous", T("ReplayPro.PrevKeyframe"), 28);
	playButton_ = makeIconButton(timelineCard, "media_play", T("ReplayPro.Play"), 34);
	nextKeyframeButton_ = makeIconButton(timelineCard, "media_next", T("ReplayPro.NextKeyframe"), 28);

	timelineControls->addWidget(prevKeyframeButton_);
	timelineControls->addWidget(playButton_);
	timelineControls->addWidget(nextKeyframeButton_);
	timelineControls->addStretch(1);
	timelineLayout->addLayout(timelineControls);
	root->addWidget(timelineCard);

	/* The core owns the live follow and the scrub throttle; the widget only
	 * forwards the gesture. */
	timeline_->setOnPlayheadChanged([this](qint64 usec) { scrubTo(usec); });
	timeline_->setOnGoLive([this]() { goLive(); });
	timeline_->setOnSelectionsChanged([this]() {
		rebuildSelectionList();
		updateControls();
	});
	timeline_->setOnMarkerDoubleClicked([this](qint64 usec) { alignSelectionToPlayhead(usec); });

	connect(powerButton_, &QToolButton::clicked, this, [this]() { toggleBuffer(); });
	connect(playButton_, &QToolButton::clicked, this, [this]() { togglePlayback(); });
	connect(prevKeyframeButton_, &QToolButton::clicked, this, [this]() { seekToKeyframe(false); });
	connect(nextKeyframeButton_, &QToolButton::clicked, this, [this]() { seekToKeyframe(true); });
	connect(panelToggleButton_, &QToolButton::clicked, this, [this]() {
		setPanelCollapsed(!panelCollapsed_);
		saveDockState();
	});

	/* Selections panel docked to the right of the preview; the header toggle
	 * collapses it so the preview can take the full width. */
	selectionPanel_ = new QFrame(this);
	selectionPanel_->setObjectName("Card");
	selectionPanel_->setFixedWidth(240);
	auto *selectionLayout = new QVBoxLayout(selectionPanel_);
	selectionLayout->setContentsMargins(10, 9, 10, 10);
	selectionLayout->setSpacing(8);

	auto *selectionHeader = new QHBoxLayout();
	selectionTitle_ = new QLabel(selectionPanel_);
	selectionTitle_->setObjectName("SectionTitle");
	selectionHeader->addWidget(selectionTitle_);
	selectionHeader->addStretch(1);
	clearButton_ = new QPushButton(T("ReplayPro.Clear"), selectionPanel_);
	clearButton_->setObjectName("LinkButton");
	clearButton_->setCursor(Qt::PointingHandCursor);
	selectionHeader->addWidget(clearButton_);
	selectionLayout->addLayout(selectionHeader);

	connect(clearButton_, &QPushButton::clicked, this, [this]() {
		timeline_->clearSelections();
		rebuildSelectionList();
		updateControls();
	});

	selectionList_ = new QListWidget(selectionPanel_);
	selectionList_->setMinimumHeight(80);
	selectionList_->setSelectionMode(QAbstractItemView::SingleSelection);
	selectionList_->setFocusPolicy(Qt::ClickFocus);
	selectionList_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
	selectionList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	/* One compact line per segment: never wrap or elide a row. */
	selectionList_->setWordWrap(false);
	selectionList_->setUniformItemSizes(true);
	selectionList_->setIconSize(QSize(16, 16));
	selectionList_->setItemDelegate(new SelectionRowDelegate(selectionList_));
	selectionList_->installEventFilter(this);
	selectionList_->viewport()->installEventFilter(this);
	selectionLayout->addWidget(selectionList_, 1);

	connect(selectionList_, &QListWidget::currentRowChanged, this, [this](int row) {
		if (timeline_)
			timeline_->setHighlightedSelection(row);
		updateControls();
	});

	exportStatusLabel_ = new QLabel(selectionPanel_);
	exportStatusLabel_->setObjectName("Muted");
	exportStatusLabel_->setWordWrap(true);
	selectionLayout->addWidget(exportStatusLabel_);

	/* Save actions sit flush with the bottom edge of the selections panel, right
	 * beneath the ranges they operate on. */
	auto *exportRow = new QHBoxLayout();
	exportRow->setSpacing(6);
	exportRow->addStretch(1);

	exportSeparateButton_ = makeIconButton(selectionPanel_, "replay-save-selection", T("ReplayPro.ExportSeparate"), 28);
	exportMergeButton_ = makeIconButton(selectionPanel_, "replay-save-merge", T("ReplayPro.ExportMerge"), 28);
	exportAllButton_ = makeIconButton(selectionPanel_, "replay-save-all", T("ReplayPro.ExportAll"), 28);

	exportRow->addWidget(exportSeparateButton_);
	exportRow->addWidget(exportMergeButton_);
	exportRow->addWidget(exportAllButton_);
	exportRow->addStretch(1);
	selectionLayout->addLayout(exportRow);

	bodyRow->addWidget(selectionPanel_);

	connect(exportSeparateButton_, &QToolButton::clicked, this,
		[this]() { exportSelections(REPLAY_EXPORT_MODE_SEPARATE); });
	connect(exportMergeButton_, &QToolButton::clicked, this,
		[this]() { exportSelections(REPLAY_EXPORT_MODE_MERGE); });
	connect(exportAllButton_, &QToolButton::clicked, this, [this]() { exportAll(); });

	setPanelCollapsed(false);
	positionFloatingControls();
}

void ReplayDock::ensureOutput()
{
	if (output_)
		return;

	const QString directory = nativeRecordOutputPath();
	outputPath_ = directory;

	obs_data_t *settings = obs_data_create();
	obs_data_set_string(settings, "directory", directory.toUtf8().constData());
	obs_data_set_string(settings, "format", "%CCYY-%MM-%DD %hh-%mm-%ss");
	obs_data_set_string(settings, "extension", "mp4");
	obs_data_set_int(settings, "max_time_sec", maxTimeSec_);
	output_ = obs_output_create(kOutputId, kOutputName, settings, nullptr);
	obs_data_release(settings);

	if (!output_) {
		blog(LOG_WARNING, "[obs-replay-pro] failed to create the replay output");
		return;
	}
}

static bool encoderRegistered(const char *id)
{
	const char *registered = nullptr;
	for (size_t i = 0; obs_enum_encoder_types(i, &registered); i++) {
		if (registered && strcmp(registered, id) == 0)
			return true;
	}
	return false;
}

/* Maps the simple-output encoder names OBS stores in the profile to the real
 * encoder ids. Hardware encoders are preferred so the buffer costs as little
 * CPU as OBS' own replay buffer. */
static const char *simpleVideoEncoderId(const char *name)
{
	if (!name || !*name)
		return "obs_x264";

	auto pick = [](const char *primary, const char *secondary) {
		if (encoderRegistered(primary))
			return primary;
		if (secondary && encoderRegistered(secondary))
			return secondary;
		return "obs_x264";
	};

	if (strcmp(name, "x264") == 0 || strcmp(name, "x264_lowcpu") == 0)
		return "obs_x264";
	if (strcmp(name, "nvenc") == 0)
		return pick("obs_nvenc_h264_tex", "ffmpeg_nvenc");
	if (strcmp(name, "nvenc_hevc") == 0)
		return pick("obs_nvenc_hevc_tex", "ffmpeg_hevc_nvenc");
	if (strcmp(name, "nvenc_av1") == 0)
		return pick("obs_nvenc_av1_tex", "ffmpeg_av1_nvenc");
	if (strcmp(name, "qsv") == 0)
		return pick("obs_qsv11_v2", "obs_qsv11");
	if (strcmp(name, "qsv_av1") == 0)
		return pick("obs_qsv11_av1", nullptr);
	if (strcmp(name, "amd") == 0)
		return pick("h264_texture_amf", nullptr);
	if (strcmp(name, "amd_hevc") == 0)
		return pick("h265_texture_amf", nullptr);
	if (strcmp(name, "amd_av1") == 0)
		return pick("av1_texture_amf", nullptr);
	if (strcmp(name, "apple_h264") == 0)
		return pick("com.apple.videotoolbox.videoencoder.ave.avc", nullptr);
	if (strcmp(name, "apple_hevc") == 0)
		return pick("com.apple.videotoolbox.videoencoder.ave.hevc", nullptr);

	return "obs_x264";
}

static obs_data_t *loadProfileEncoderSettings(const char *fileName)
{
	char *profilePath = obs_frontend_get_current_profile_path();
	if (!profilePath)
		return nullptr;

	char *json = os_quick_read_utf8_file((std::string(profilePath) + "/" + fileName).c_str());
	bfree(profilePath);
	if (!json)
		return nullptr;

	obs_data_t *settings = obs_data_create_from_json(json);
	bfree(json);
	return settings;
}

/* Builds the video encoder OBS itself would use for recording, so plugins get
 * the same hardware acceleration instead of a private software x264 instance.
 * Returns nullptr when the profile cannot describe an encoder. */
static obs_encoder_t *createProfileVideoEncoder()
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return nullptr;

	const char *mode = config_get_string(config, "Output", "Mode");
	const bool advanced = mode && strcmp(mode, "Advanced") == 0;

	std::string encoderId;
	const char *settingsFile = nullptr;

	if (advanced) {
		const char *rec = config_get_string(config, "AdvOut", "RecEncoder");
		if (rec && *rec && strcmp(rec, "none") != 0) {
			encoderId = rec;
			settingsFile = "recordEncoder.json";
		} else {
			const char *stream = config_get_string(config, "AdvOut", "Encoder");
			if (!stream || !*stream)
				return nullptr;
			encoderId = stream;
			settingsFile = "streamEncoder.json";
		}
	} else {
		const char *quality = config_get_string(config, "SimpleOutput", "RecQuality");
		const bool useStream = quality && strcmp(quality, "Stream") == 0;
		const char *name = config_get_string(config, "SimpleOutput", useStream ? "StreamEncoder" : "RecEncoder");
		encoderId = simpleVideoEncoderId(name);
	}

	if (!encoderRegistered(encoderId.c_str()))
		return nullptr;

	obs_data_t *settings = settingsFile ? loadProfileEncoderSettings(settingsFile) : nullptr;
	if (!settings) {
		settings = obs_data_create();
		obs_data_t *defaults = obs_encoder_defaults(encoderId.c_str());
		if (defaults) {
			obs_data_apply(settings, defaults);
			obs_data_release(defaults);
		}

		if (!advanced) {
			obs_data_set_string(settings, "rate_control", "CBR");
			int bitrate = config_get_int(config, "SimpleOutput", "VBitrate");
			obs_data_set_int(settings, "bitrate", bitrate > 0 ? bitrate : 8000);
		}
	}

	obs_encoder_t *encoder =
		obs_video_encoder_create(encoderId.c_str(), "obs-replay-pro-video", settings, nullptr);
	obs_data_release(settings);

	if (encoder)
		blog(LOG_INFO, "[obs-replay-pro] created video encoder '%s' from the OBS profile", encoderId.c_str());

	return encoder;
}

/* Builds the encoders used by the replay output. The encoders are owned
 * exclusively by this plugin: borrowing the encoders of OBS' own outputs kept
 * them active, and OBS then failed to apply its own video/audio settings
 * ("Cannot apply a new video_t object while the encoder is active"), leaving
 * OBS' output pipeline wedged until a restart. The encoder configured in the
 * OBS profile is created instead, so the recorded format matches what OBS
 * itself would produce. The preview decoder reads the codec from the bound
 * encoder, so it always matches the encoded packets. */
void ReplayDock::bindEncoders()
{
	if (!output_ || obs_output_active(output_))
		return;

	if (!videoEncoder_) {
		obs_encoder_t *video = createProfileVideoEncoder();
		if (!video) {
			blog(LOG_WARNING, "[obs-replay-pro] no usable OBS encoder found, falling back to x264");
			obs_data_t *videoSettings = obs_data_create();
			obs_data_set_string(videoSettings, "rate_control", "CBR");
			obs_data_set_int(videoSettings, "bitrate", 8000);
			obs_data_set_int(videoSettings, "keyint_sec", 2);
			obs_data_set_string(videoSettings, "preset", "veryfast");
			video = obs_video_encoder_create("obs_x264", "obs-replay-pro-video", videoSettings, nullptr);
			obs_data_release(videoSettings);
		}

		if (video) {
			obs_encoder_set_video(video, obs_get_video());
			videoEncoder_ = video;
		} else {
			blog(LOG_WARNING, "[obs-replay-pro] failed to create the video encoder");
		}
	}

	if (videoEncoder_)
		obs_output_set_video_encoder(output_, videoEncoder_);

	/* One AAC encoder per track selected in the OBS recording settings, bound
	 * to contiguous output slots: the export muxer walks the slots until it
	 * finds an empty one, so the selection must stay packed. */
	const int tracks = nativeRecordTracksMask();
	int audioSlots = 0;

	for (int i = 0; i < MAX_AUDIO_MIXES; i++) {
		if ((tracks & (1 << i)) == 0)
			continue;

		if (!audioEncoders_[i]) {
			obs_data_t *audioSettings = obs_data_create();
			obs_data_set_int(audioSettings, "bitrate", nativeRecordAudioBitrateKbps(i));
			const std::string name = "obs-replay-pro-audio-" + std::to_string(i + 1);
			audioEncoders_[i] =
				obs_audio_encoder_create("ffmpeg_aac", name.c_str(), audioSettings, i, nullptr);
			obs_data_release(audioSettings);

			if (audioEncoders_[i])
				obs_encoder_set_audio(audioEncoders_[i], obs_get_audio());
			else
				blog(LOG_WARNING, "[obs-replay-pro] failed to create the AAC encoder for track %d", i + 1);
		}

		if (audioEncoders_[i])
			obs_output_set_audio_encoder(output_, audioEncoders_[i], audioSlots++);
	}

	/* Drop encoders left in higher slots by a previous track selection. */
	for (; audioSlots < MAX_AUDIO_MIXES; audioSlots++)
		obs_output_set_audio_encoder(output_, nullptr, audioSlots);
}

void ReplayDock::toggleBuffer()
{
	ensureOutput();
	if (!output_)
		return;

	if (obs_output_active(output_))
		stopBuffer();
	else
		startBuffer();
}

void ReplayDock::startBuffer()
{
	ensureOutput();
	if (!output_ || obs_output_active(output_))
		return;

	bindEncoders();
	syncMaxTime();
	if (!obs_output_start(output_))
		blog(LOG_WARNING, "[obs-replay-pro] failed to start the replay buffer");

	refreshBufferState();
}

void ReplayDock::stopBuffer()
{
	if (!output_ || !obs_output_active(output_))
		return;

	stopPlayback();
	obs_output_stop(output_);
	refreshBufferState();
}

void ReplayDock::saveReplay()
{
	if (!output_ || !obs_output_active(output_))
		return;

	uint8_t stack[512];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_SAVE, &cd);
	calldata_free(&cd);
}

void ReplayDock::syncMaxTime()
{
	/* The maximum cache time is fully owned by the native replay buffer
	 * settings; nothing is persisted separately by this plugin. */
	const int seconds = nativeReplayBufferTimeSec();
	if (seconds == maxTimeSec_)
		return;

	maxTimeSec_ = seconds;

	if (output_) {
		uint8_t stack[512];
		calldata_t cd;
		calldata_init_fixed(&cd, stack, sizeof(stack));
		calldata_set_int(&cd, "max_time_sec", maxTimeSec_);
		proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_SET_LIMITS, &cd);
		calldata_free(&cd);
	}

	replay_core_dock_effects effects{};
	replay_core_dock_set_max_time(model_, (int64_t)maxTimeSec_ * 1000000, &effects);
	applyModelEffects(effects);
}

void ReplayDock::syncOutputPath()
{
	/* The recording folder can be changed while the buffer runs; keep the export
	 * destination in step with the native recording output. */
	const QString path = nativeRecordOutputPath();
	if (path == outputPath_)
		return;

	outputPath_ = path;

	if (!output_)
		return;

	obs_data_t *settings = obs_output_get_settings(output_);
	if (!settings)
		return;

	obs_data_set_string(settings, "directory", path.toUtf8().constData());
	obs_output_update(output_, settings);
	obs_data_release(settings);
}

void ReplayDock::setPanelCollapsed(bool collapsed)
{
	panelCollapsed_ = collapsed;

	if (selectionPanel_)
		selectionPanel_->setVisible(!collapsed);

	if (panelToggleButton_)
		panelToggleButton_->setIcon(replayIcon(collapsed ? "left" : "right"));
}

/* Keeps the floating controls glued to the picture's top corners, including when
 * the selections panel is collapsed or the dock is resized. */
void ReplayDock::positionFloatingControls()
{
	if (!preview_)
		return;

	constexpr int kInset = 10;

	if (powerButton_)
		powerButton_->move(kInset, kInset);
	if (panelToggleButton_)
		panelToggleButton_->move(preview_->width() - kInset - panelToggleButton_->width(), kInset);
}

bool ReplayDock::eventFilter(QObject *watched, QEvent *event)
{
	if (watched == preview_ && event->type() == QEvent::Resize)
		positionFloatingControls();

	if (watched == selectionList_ && event->type() == QEvent::KeyPress) {
		auto *key = static_cast<QKeyEvent *>(event);
		if (key->key() == Qt::Key_Delete) {
			deleteSelectedSelection();
			return true;
		}
	}

	/* The trailing glyph drawn by SelectionRowDelegate deletes its own row. */
	if (selectionList_ && watched == selectionList_->viewport() && event->type() == QEvent::MouseButtonPress) {
		auto *mouse = static_cast<QMouseEvent *>(event);
		if (mouse->button() == Qt::LeftButton) {
			const QPoint pos = mouse->position().toPoint();
			const QModelIndex index = selectionList_->indexAt(pos);
			if (index.isValid() &&
			    SelectionRowDelegate::hitsDelete(selectionList_->visualRect(index), pos)) {
				deleteSelectionAt(index.row());
				return true;
			}
		}
	}

	return QWidget::eventFilter(watched, event);
}

/* Double clicking the playhead marker snaps the nearest end of the last
 * selection to the keyframe the playhead sits on, like the replay panel. */
void ReplayDock::alignSelectionToPlayhead(qint64 usec)
{
	if (!output_ || !dockSnapshot().buffer_active)
		return;

	uint8_t stack[512];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "time_usec", usec);
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_FIND_KEYFRAME, &cd);
	const long long ordinal = calldata_int(&cd, "ordinal");
	const qint64 dts = (qint64)calldata_int(&cd, "dts_usec");
	calldata_free(&cd);

	if (ordinal == REPLAY_INVALID_ORDINAL)
		return;

	timeline_->moveSelectionEndpoint(dts);
}

void ReplayDock::loadDockState()
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return;

	setPanelCollapsed(config_get_bool(config, "obs-replay-pro", "selection_collapsed"));
}

void ReplayDock::saveDockState()
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return;

	if (config_get_bool(config, "obs-replay-pro", "selection_collapsed") == panelCollapsed_)
		return;

	config_set_bool(config, "obs-replay-pro", "selection_collapsed", panelCollapsed_);
	config_save_safe(config, "tmp", nullptr);
}

/* The core decides whether this press pauses or starts, and where playback
 * begins; the shell only reports the answer of the player proc. */
void ReplayDock::togglePlayback()
{
	replay_core_dock_effects effects{};
	replay_core_dock_toggle_playback(model_, nowMs(), &effects);
	applyModelEffects(effects);
}

void ReplayDock::stopPlayback()
{
	replay_core_dock_effects effects{};
	replay_core_dock_stop_playback(model_, &effects);
	applyModelEffects(effects);
}

void ReplayDock::onTimer()
{
	switch (replay_core_ui_take_action()) {
	case REPLAY_UI_ACTION_TOGGLE_BUFFER:
		toggleBuffer();
		break;
	case REPLAY_UI_ACTION_SAVE_REPLAY:
		saveReplay();
		break;
	case REPLAY_UI_ACTION_TOGGLE_PLAYBACK:
		togglePlayback();
		break;
	case REPLAY_UI_ACTION_EXPORT_ALL:
		exportAll();
		break;
	case REPLAY_UI_ACTION_SEEK_BACKWARD: {
		const replay_core_dock_state state = dockSnapshot();
		if (state.buffer_active)
			seekTo(std::max<int64_t>(state.buffer_start, state.playhead - 5000000));
		break;
	}
	case REPLAY_UI_ACTION_SEEK_FORWARD: {
		const replay_core_dock_state state = dockSnapshot();
		if (state.buffer_active)
			seekTo(std::min<int64_t>(state.buffer_end, state.playhead + 5000000));
		break;
	}
	case REPLAY_UI_ACTION_GO_LIVE:
		goLive();
		break;
	default:
		break;
	}

	refreshBufferState();
	pollExportStatus();

	/* The core picks the branch: the playback schedule, the decode still in
	 * flight, or the idle heartbeat that refreshes the still. */
	const replay_core_dock_state snapshot = dockSnapshot();
	if (snapshot.playing) {
		advancePlayback();
	} else if (snapshot.preview_pending) {
		updatePreviewFrame();
	} else {
		replay_core_dock_effects effects{};
		replay_core_dock_tick_preview(model_, nowMs(), isVisible() ? 1 : 0, &effects);
		applyModelEffects(effects);
	}

	updateControls();

	const replay_core_dock_state state = dockSnapshot();
	replay_core_ui_update_dock_state(state.buffer_active, state.buffer_start, state.buffer_end,
					 state.max_duration_usec, state.playhead, state.playing,
					 state.export_state, state.export_error, state.selection_count);

	/* The native replay buffer hotkey may be rebound and its buffer duration
	 * changed at any time; refresh both every couple of seconds. */
	if (++hotkeySyncTicks_ >= 40) {
		hotkeySyncTicks_ = 0;
		syncHotkeyBindings();
		syncMaxTime();
		syncOutputPath();
	}
}

/* Folds one poll of the output into the core, which drives the buffer
 * lifecycle: switching on follows the live edge, switching off drops the
 * preview, the range and the playhead. */
void ReplayDock::refreshBufferState()
{
	replay_core_dock_effects effects{};

	if (!output_ || !obs_output_active(output_)) {
		replay_core_dock_sync_buffer(model_, 0, 0, 0, 0, &effects);
		applyModelEffects(effects);
		return;
	}

	uint8_t stack[2048];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_GET_INFO, &cd);

	const qint64 start = (qint64)calldata_int(&cd, "start_time_usec");
	const qint64 end = (qint64)calldata_int(&cd, "end_time_usec");
	/* The axis length comes from the buffer's configured duration, not from how
	 * much has been buffered so far. */
	const qint64 maxTime = (qint64)calldata_int(&cd, "max_time_usec");
	calldata_free(&cd);

	replay_core_dock_sync_buffer(model_, 1, start, end, maxTime, &effects);
	applyModelEffects(effects);
}

void ReplayDock::pollExportStatus()
{
	if (!output_)
		return;

	uint8_t stack[512];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_GET_EXPORT_STATUS, &cd);
	const int state = (int)calldata_int(&cd, "state");
	const int error = (int)calldata_int(&cd, "error");
	calldata_free(&cd);

	replay_core_dock_effects effects{};
	replay_core_dock_apply_export_status(model_, state, error, &effects);
	applyModelEffects(effects);
}

void ReplayDock::updatePreviewFrame()
{
	int status = REPLAY_FRAME_FAILED;
	int width = 0;
	int height = 0;
	size_t size = 0;

	if (!callFrameCopy(output_, previewRequestId_, nullptr, 0, &status, &width, &height, &size)) {
		if (status != REPLAY_FRAME_PENDING)
			replay_core_dock_set_preview_pending(model_, 0);
		return;
	}

	if (width <= 0 || height <= 0 || size == 0) {
		replay_core_dock_set_preview_pending(model_, 0);
		return;
	}

	QImage image(width, height, QImage::Format_RGBA8888);
	if ((size_t)image.sizeInBytes() < size) {
		replay_core_dock_set_preview_pending(model_, 0);
		return;
	}

	if (!callFrameCopy(output_, previewRequestId_, image.bits(), (size_t)image.sizeInBytes(), &status, &width,
			   &height, &size)) {
		return;
	}

	replay_core_dock_set_preview_pending(model_, 0);
	preview_->setImage(image);
}

/* The core owns the playback clock and decides when the session ends; the
 * shell only decodes the frame it reports as due. */
void ReplayDock::advancePlayback()
{
	if (!output_)
		return;

	const int64_t target = replay_core_dock_playback_target(model_, nowNs());

	int status = REPLAY_PLAYBACK_FAILED;
	int width = 0;
	int height = 0;
	size_t size = 0;
	int64_t dts = 0;

	replay_core_dock_effects effects{};

	if (!callNextPlaybackFrame(output_, nullptr, 0, target, &status, &width, &height, &size, &dts)) {
		replay_core_dock_playback_frame(model_, nowMs(), status, dts, target, 0, 0, 0, &effects);
		applyModelEffects(effects);
		return;
	}

	replay_core_dock_playback_frame(model_, nowMs(), status, dts, target, width, height, (int64_t)size, &effects);
	applyModelEffects(effects);

	/* The frame is decoded but not due yet; keep it queued. */
	if (!effects.frame_due)
		return;

	QImage image(width, height, QImage::Format_RGBA8888);
	if ((size_t)image.sizeInBytes() < size)
		return;

	if (!callNextPlaybackFrame(output_, image.bits(), (size_t)image.sizeInBytes(), target, &status, &width,
				   &height, &size, &dts)) {
		return;
	}

	preview_->setImage(image);

	replay_core_dock_effects advanced{};
	replay_core_dock_playback_advanced(model_, dts, &advanced);
	applyModelEffects(advanced);
}

/* Issues the decode request the core asked for and reports whether libobs
 * accepted it, so the core knows a frame is still in flight. */
void ReplayDock::requestPreviewFrame(int64_t usec, uint64_t requestId)
{
	previewRequestId_ = requestId;

	if (!output_ || !obs_output_active(output_)) {
		replay_core_dock_set_preview_pending(model_, 0);
		return;
	}

	uint8_t stack[1024];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "time_usec", usec);
	calldata_set_int(&cd, "request_id", (long long)requestId);
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_REQUEST_FULL_FRAME, &cd);
	const int accepted = (int)calldata_int(&cd, "accepted");
	calldata_free(&cd);

	replay_core_dock_set_preview_pending(model_, accepted != 0 ? 1 : 0);
}

void ReplayDock::seekTo(qint64 usec)
{
	replay_core_dock_effects effects{};
	replay_core_dock_seek(model_, usec, nowMs(), &effects);
	applyModelEffects(effects);
}

void ReplayDock::scrubTo(qint64 usec)
{
	replay_core_dock_effects effects{};
	replay_core_dock_scrub(model_, usec, nowMs(), &effects);
	applyModelEffects(effects);
}

void ReplayDock::goLive()
{
	replay_core_dock_effects effects{};
	replay_core_dock_go_live(model_, nowMs(), &effects);
	applyModelEffects(effects);
}

void ReplayDock::seekToKeyframe(bool forward)
{
	const replay_core_dock_state snapshot = dockSnapshot();
	if (!output_ || !snapshot.can_seek_keyframe)
		return;

	uint8_t stack[512];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "time_usec", (long long)snapshot.playhead);
	proc_handler_call(obs_output_get_proc_handler(output_),
			  forward ? REPLAY_PROC_FIND_NEXT_KEYFRAME : REPLAY_PROC_FIND_PREV_KEYFRAME, &cd);
	const long long ordinal = calldata_int(&cd, "ordinal");
	const qint64 dts = (qint64)calldata_int(&cd, "dts_usec");
	calldata_free(&cd);

	if (ordinal == REPLAY_INVALID_ORDINAL)
		return;

	stopPlayback();
	seekTo(std::clamp<qint64>(dts, snapshot.buffer_start, snapshot.buffer_end));
}

void ReplayDock::exportSelections(int mode)
{
	exportRanges(collectExportRanges(false), mode);
}

void ReplayDock::exportAll()
{
	/* The whole buffered window is just a single-range export. */
	exportRanges(collectExportRanges(true), REPLAY_EXPORT_MODE_SEPARATE);
}

/* The selections in list order, or the whole window, as the flat start/end
 * pairs the export proc expects. */
std::vector<int64_t> ReplayDock::collectExportRanges(bool all) const
{
	const int32_t total = replay_core_dock_export_ranges(model_, all ? 1 : 0, nullptr, 0);
	if (total <= 0)
		return {};

	std::vector<replay_core_dock_range> ranges((size_t)total);
	replay_core_dock_export_ranges(model_, all ? 1 : 0, ranges.data(), total);

	std::vector<int64_t> flat;
	flat.reserve(ranges.size() * 2);
	for (const replay_core_dock_range &range : ranges) {
		flat.push_back(range.start_usec);
		flat.push_back(range.end_usec);
	}

	return flat;
}

void ReplayDock::exportRanges(const std::vector<int64_t> &ranges, int mode)
{
	if (!output_)
		return;

	if (!obs_output_active(output_)) {
		exportStatusLabel_->setText(T("ReplayPro.ExportInactive"));
		return;
	}

	if (ranges.size() < 2)
		return;

	uint8_t stack[1024];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "count", (long long)(ranges.size() / 2));
	calldata_set_ptr(&cd, "ranges", const_cast<int64_t *>(ranges.data()));
	calldata_set_int(&cd, "mode", mode);
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_EXPORT_SELECTIONS, &cd);
	const int result = (int)calldata_int(&cd, "result");
	calldata_free(&cd);

	if (result != REPLAY_EXPORT_ERR_NONE) {
		showExportError(result);
		updateControls();
		return;
	}

	replay_core_dock_effects effects{};
	replay_core_dock_apply_export_status(model_, REPLAY_EXPORT_RUNNING, REPLAY_EXPORT_ERR_NONE, &effects);
	applyModelEffects(effects);
}

void ReplayDock::rebuildSelectionList()
{
	if (!selectionList_)
		return;

	/* Clearing the list resets the current row, which would drop the emphasis on
	 * the axis; remember it first so it can be restored below. */
	const int highlighted = timeline_ ? timeline_->highlightedSelection() : -1;
	selectionList_->clear();

	const int32_t total = replay_core_dock_rows(model_, nullptr, 0);
	selectionTitle_->setText(QStringLiteral("%1  %2").arg(T("ReplayPro.Selections"), QString::number(total)));

	if (total <= 0) {
		timeline_->setHighlightedSelection(-1);
		auto *item = new QListWidgetItem(T("ReplayPro.NoSelections"), selectionList_);
		item->setFlags(Qt::NoItemFlags);
		item->setForeground(QColor(255, 255, 255, 90));
		return;
	}

	std::vector<replay_core_dock_row> rows((size_t)total);
	replay_core_dock_rows(model_, rows.data(), total);

	for (const replay_core_dock_row &row : rows) {
		/* Compact one-line label: the number lives in the colored badge, so the
		 * text only needs the range and a short span. */
		const QString spanText = row.span_usec >= 60000000
						 ? formatDuration(row.span_usec)
						 : QString::number(row.span_usec / 1000000.0, 'f', 2) + QStringLiteral("s");
		auto *item = new QListWidgetItem(T("ReplayPro.Selection")
							 .arg(formatDuration(row.start_usec))
							 .arg(formatDuration(row.end_usec))
							 .arg(spanText),
						 selectionList_);
		item->setSizeHint(QSize(0, 22));

		/* Numbered color badge, matching the color of this segment on the axis. */
		QPixmap badge(16, 16);
		badge.fill(Qt::transparent);
		QPainter painter(&badge);
		painter.setRenderHint(QPainter::Antialiasing, true);
		painter.setPen(Qt::NoPen);
		painter.setBrush(timeline_->selectionColor(row.index));
		painter.drawRoundedRect(QRectF(0, 0, 16, 16), 3, 3);
		QFont numberFont = painter.font();
		numberFont.setPixelSize(10);
		numberFont.setBold(true);
		painter.setFont(numberFont);
		painter.setPen(Qt::white);
		painter.drawText(QRectF(0, 0, 16, 16), Qt::AlignCenter, QString::number(row.index + 1));
		painter.end();
		item->setIcon(QIcon(badge));
	}

	if (highlighted >= 0 && highlighted < total)
		selectionList_->setCurrentRow(highlighted);
}

void ReplayDock::deleteSelectedSelection()
{
	if (!selectionList_ || !timeline_)
		return;

	deleteSelectionAt(selectionList_->currentRow());
}

void ReplayDock::deleteSelectionAt(int row)
{
	if (!timeline_)
		return;

	if (row < 0 || row >= dockSnapshot().selection_count)
		return;

	timeline_->removeSelection(row);
	rebuildSelectionList();
	updateControls();
}

void ReplayDock::updateControls()
{
	const replay_core_dock_state snapshot = dockSnapshot();

	if (powerButton_) {
		const QString tip = snapshot.buffer_active ? T("ReplayPro.Stop") : T("ReplayPro.Start");
		if (powerButton_->toolTip() != tip)
			powerButton_->setToolTip(tip);
		powerButton_->setActive(snapshot.buffer_active);
	}
	if (playButton_) {
		const QString tip = snapshot.playing ? T("ReplayPro.Pause") : T("ReplayPro.Play");
		if (playButton_->toolTip() != tip) {
			playButton_->setIcon(replayIcon(snapshot.playing ? "media_pause" : "media_play"));
			playButton_->setToolTip(tip);
		}
		playButton_->setEnabled(snapshot.can_play);
	}
	if (prevKeyframeButton_)
		prevKeyframeButton_->setEnabled(snapshot.can_seek_keyframe);
	if (nextKeyframeButton_)
		nextKeyframeButton_->setEnabled(snapshot.can_seek_keyframe);

	if (timeline_)
		timeline_->setEnabled(snapshot.buffer_active);

	if (exportSeparateButton_)
		exportSeparateButton_->setEnabled(snapshot.can_export_separate);
	if (exportMergeButton_)
		exportMergeButton_->setEnabled(snapshot.can_export_merge);
	if (exportAllButton_)
		exportAllButton_->setEnabled(snapshot.can_export_all);
	if (clearButton_)
		clearButton_->setEnabled(snapshot.can_clear);
}

/* --------------------------------------------------------------- core glue */

replay_core_dock_state ReplayDock::dockSnapshot() const
{
	replay_core_dock_state snapshot = {};
	replay_core_dock_snapshot(model_, &snapshot);
	return snapshot;
}

/* Turns one call's effects into widget and libobs actions, in the order the
 * core relies on: the player first, then the paint-side mirror, then the
 * decode requests it scheduled. */
void ReplayDock::applyModelEffects(const replay_core_dock_effects &effects)
{
	if (effects.stop_player)
		sendPlayerStop();

	if (effects.play_request)
		startPlaybackSession(effects.play_start_usec);

	if (effects.range_changed)
		timeline_->setRange(effects.range_start, effects.range_end);
	if (effects.playhead_changed)
		timeline_->setPlayhead(effects.playhead_usec);
	if (effects.max_duration_changed)
		timeline_->setMaxDuration(effects.max_duration_usec);
	if (effects.reset_zoom)
		timeline_->resetZoom();
	if (effects.clear_preview)
		preview_->clearImage();

	if (effects.preview_request)
		requestPreviewFrame(effects.preview_usec, effects.preview_request_id);

	if (effects.status_cleared)
		exportStatusLabel_->clear();
	if (effects.status_changed)
		applyExportStatusText();

	if (effects.playback_interval_ms > 0)
		timer_->setInterval(effects.playback_interval_ms);

	if (effects.changed)
		updateControls();
}

void ReplayDock::sendPlayerStop()
{
	if (!output_)
		return;

	uint8_t stack[512];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_PLAYER_STOP, &cd);
	calldata_free(&cd);
}

/* Reports the player's answer back so the core can start or drop the session. */
void ReplayDock::startPlaybackSession(int64_t startUsec)
{
	int accepted = 0;

	if (output_) {
		uint8_t stack[512];
		calldata_t cd;
		calldata_init_fixed(&cd, stack, sizeof(stack));
		calldata_set_int(&cd, "time_usec", (long long)startUsec);
		proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_PLAYER_START, &cd);
		accepted = (int)calldata_int(&cd, "accepted");
		calldata_free(&cd);
	}

	replay_core_dock_effects effects{};
	replay_core_dock_playback_started(model_, accepted, nowNs(), &effects);
	applyModelEffects(effects);
}

void ReplayDock::applyExportStatusText()
{
	const replay_core_dock_state snapshot = dockSnapshot();

	switch (snapshot.export_state) {
	case REPLAY_EXPORT_RUNNING:
		exportStatusLabel_->setText(T("ReplayPro.Exporting"));
		break;
	case REPLAY_EXPORT_DONE:
		exportStatusLabel_->setText(T("ReplayPro.ExportDone"));
		break;
	case REPLAY_EXPORT_FAILED:
		showExportError(snapshot.export_error);
		break;
	case REPLAY_EXPORT_IDLE:
	default:
		break;
	}
}

void ReplayDock::showExportError(int error)
{
	exportStatusLabel_->setText(exportErrorText(error));
}

namespace {

ReplayDock *g_dock = nullptr;
bool g_controller_only = false;
obs_hotkey_id g_startHotkey = OBS_INVALID_HOTKEY_ID;
obs_hotkey_id g_stopHotkey = OBS_INVALID_HOTKEY_ID;
std::string g_nativeHotkeySignature;

/* OBS's native replay hotkeys are a pair: when one key is bound to both the
 * start and the stop action, the pair acts as a toggle. Mirror that here, so a
 * single key press is not delivered to both actions at once. */
std::atomic<bool> g_startOwnsPress{false};

struct NativeHotkeyIds {
	obs_hotkey_id start = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id stop = OBS_INVALID_HOTKEY_ID;
};

bool findNativeHotkey(void *data, obs_hotkey_id id, obs_hotkey_t *key)
{
	auto *ids = static_cast<NativeHotkeyIds *>(data);
	const char *name = obs_hotkey_get_name(key);
	if (!name)
		return true;

	if (ids->start == OBS_INVALID_HOTKEY_ID && std::strcmp(name, kNativeReplayStartHotkey) == 0)
		ids->start = id;
	else if (ids->stop == OBS_INVALID_HOTKEY_ID && std::strcmp(name, kNativeReplayStopHotkey) == 0)
		ids->stop = id;

	return ids->start == OBS_INVALID_HOTKEY_ID || ids->stop == OBS_INVALID_HOTKEY_ID;
}

void appendHotkeyBindings(obs_data_array_t *dest, obs_hotkey_id id)
{
	if (id == OBS_INVALID_HOTKEY_ID)
		return;

	obs_data_array_t *bindings = obs_hotkey_save(id);
	if (!bindings)
		return;

	const size_t count = obs_data_array_count(bindings);
	for (size_t i = 0; i < count; i++) {
		obs_data_t *item = obs_data_array_item(bindings, i);
		if (!item)
			continue;
		obs_data_array_push_back(dest, item);
		obs_data_release(item);
	}

	obs_data_array_release(bindings);
}

void startBufferHotkey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	/* Releasing the key ends this press, exactly like OBS's hotkey pair. */
	if (!pressed) {
		g_startOwnsPress = false;
		return;
	}

	auto *dock = static_cast<ReplayDock *>(data);
	if (!dock || g_startOwnsPress)
		return;

	/* The same key may be bound to both actions; when the buffer is already
	 * running the stop side owns this press instead. */
	if (dock->isBufferActive())
		return;

	g_startOwnsPress = true;

	/* Always touch the buffer on the UI thread, regardless of the thread the
	 * hotkey callback is delivered on. */
	QMetaObject::invokeMethod(
		dock, [dock]() { dock->startBuffer(); }, Qt::QueuedConnection);
}

void stopBufferHotkey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (!pressed || g_startOwnsPress)
		return;

	auto *dock = static_cast<ReplayDock *>(data);
	if (!dock || !dock->isBufferActive())
		return;

	QMetaObject::invokeMethod(
		dock, [dock]() { dock->stopBuffer(); }, Qt::QueuedConnection);
}

} // namespace

/* Mirror the bindings of the native replay buffer hotkeys onto our own start
 * and stop hotkeys, so pressing the key the user already configured for OBS
 * drives this buffer too. Called on load and periodically to pick up
 * rebinding in the settings. */
namespace {

void syncHotkeyBindings()
{
	if (g_startHotkey == OBS_INVALID_HOTKEY_ID && g_stopHotkey == OBS_INVALID_HOTKEY_ID)
		return;

	NativeHotkeyIds ids;
	obs_enum_hotkeys(findNativeHotkey, &ids);
	if (ids.start == OBS_INVALID_HOTKEY_ID && ids.stop == OBS_INVALID_HOTKEY_ID)
		return;

	obs_data_array_t *startBindings = obs_data_array_create();
	obs_data_array_t *stopBindings = obs_data_array_create();
	appendHotkeyBindings(startBindings, ids.start);
	appendHotkeyBindings(stopBindings, ids.stop);

	obs_data_t *signatureData = obs_data_create();
	obs_data_set_array(signatureData, "start", startBindings);
	obs_data_set_array(signatureData, "stop", stopBindings);
	const char *json = obs_data_get_json(signatureData);
	const std::string signature = json ? json : "";
	obs_data_release(signatureData);

	if (signature != g_nativeHotkeySignature) {
		g_nativeHotkeySignature = signature;
		obs_hotkey_load(g_startHotkey, startBindings);
		obs_hotkey_load(g_stopHotkey, stopBindings);
	}

	obs_data_array_release(startBindings);
	obs_data_array_release(stopBindings);
}

} // namespace

void replay_dock_register(void)
{
	if (g_dock)
		return;

	g_dock = new ReplayDock();
	g_controller_only = false;
	const char *title = obs_module_text("ReplayPro.DockTitle");
	if (obs_frontend_add_dock_by_id(kDockId, title, g_dock)) {
		g_startHotkey = obs_hotkey_register_frontend("obs-replay-pro.StartBuffer",
							     obs_module_text("ReplayPro.HotkeyStart"),
							     startBufferHotkey, g_dock);
		g_stopHotkey = obs_hotkey_register_frontend("obs-replay-pro.StopBuffer",
							    obs_module_text("ReplayPro.HotkeyStop"),
							    stopBufferHotkey, g_dock);
		syncHotkeyBindings();
	} else {
		blog(LOG_WARNING, "[obs-replay-pro] the frontend rejected the replay dock");
		delete g_dock;
		g_dock = nullptr;
	}
}

void replay_dock_unregister(void)
{
	if (g_startHotkey != OBS_INVALID_HOTKEY_ID) {
		obs_hotkey_unregister(g_startHotkey);
		g_startHotkey = OBS_INVALID_HOTKEY_ID;
	}
	if (g_stopHotkey != OBS_INVALID_HOTKEY_ID) {
		obs_hotkey_unregister(g_stopHotkey);
		g_stopHotkey = OBS_INVALID_HOTKEY_ID;
	}
	g_nativeHotkeySignature.clear();

	if (!g_dock)
		return;

	/* The frontend owns the widget once the dock was added; removing the dock
	 * deletes both the QDockWidget and this widget. */
	obs_frontend_remove_dock(kDockId);
	g_dock = nullptr;
}

void replay_dock_create_controller(void)
{
	if (g_dock)
		return;

	g_dock = new ReplayDock();
	g_controller_only = true;
	g_startHotkey = obs_hotkey_register_frontend("obs-replay-pro.StartBuffer",
						     obs_module_text("ReplayPro.HotkeyStart"),
						     startBufferHotkey, g_dock);
	g_stopHotkey = obs_hotkey_register_frontend("obs-replay-pro.StopBuffer",
						    obs_module_text("ReplayPro.HotkeyStop"),
						    stopBufferHotkey, g_dock);
	syncHotkeyBindings();
}

void replay_dock_destroy_controller(void)
{
	if (!g_dock || !g_controller_only)
		return;

	if (g_startHotkey != OBS_INVALID_HOTKEY_ID) {
		obs_hotkey_unregister(g_startHotkey);
		g_startHotkey = OBS_INVALID_HOTKEY_ID;
	}
	if (g_stopHotkey != OBS_INVALID_HOTKEY_ID) {
		obs_hotkey_unregister(g_stopHotkey);
		g_stopHotkey = OBS_INVALID_HOTKEY_ID;
	}
	g_nativeHotkeySignature.clear();

	delete g_dock;
	g_dock = nullptr;
	g_controller_only = false;
}
