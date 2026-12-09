#include "replay-dock.h"

#include "replay-interface.h"
#include "replay-timeline.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <util/platform.h>

#include <QDir>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <vector>

namespace {

const char *const kOutputId = "obs_replay_pro";
const char *const kOutputName = "OBS Replay Pro";
const char *const kDockId = "obs-replay-pro";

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

QString formatBytes(qint64 bytes)
{
	if (bytes < 0)
		bytes = 0;

	const double mb = (double)bytes / (1024.0 * 1024.0);
	return QString::number(mb, 'f', 1) + " MB";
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
	uint8_t stack[192];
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
	uint8_t stack[224];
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
		painter.fillRect(rect(), QColor(18, 18, 20));

		if (image_.isNull()) {
			painter.setPen(QColor(150, 150, 150));
			painter.drawText(rect(), Qt::AlignCenter, T("ReplayPro.PreviewPlaceholder"));
			return;
		}

		const QSize target = image_.size().scaled(size(), Qt::KeepAspectRatio);
		const QRect dst((width() - target.width()) / 2, (height() - target.height()) / 2, target.width(),
				target.height());
		painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
		painter.drawImage(dst, image_);
	}

private:
	QImage image_;
};

} // namespace

class ReplayDock : public QWidget {
public:
	explicit ReplayDock(QWidget *parent = nullptr);
	~ReplayDock() override;

private:
	void buildUi();
	void ensureOutput();
	void bindEncoders();
	void toggleBuffer();
	void applyLimits();
	void togglePlayback();
	void stopPlayback();

	void onTimer();
	void refreshBufferState();
	void pollExportStatus();
	void updatePreviewFrame();
	void advancePlayback();
	void requestPreview(qint64 usec);
	void seekTo(qint64 usec);
	void exportSelections(int mode);
	void rebuildSelectionList();
	void updateControls();
	void showExportError(int error);

	qint64 currentPlayhead() const { return playhead_; }

	ReplayPreview *preview_ = nullptr;
	ReplayTimeline *timeline_ = nullptr;
	QLabel *statusLabel_ = nullptr;
	QLabel *exportStatusLabel_ = nullptr;
	QPushButton *startButton_ = nullptr;
	QPushButton *playButton_ = nullptr;
	QPushButton *applyButton_ = nullptr;
	QPushButton *clearButton_ = nullptr;
	QPushButton *exportSeparateButton_ = nullptr;
	QPushButton *exportMergeButton_ = nullptr;
	QSpinBox *maxTimeSpin_ = nullptr;
	QListWidget *selectionList_ = nullptr;
	QTimer *timer_ = nullptr;

	obs_output_t *output_ = nullptr;
	obs_encoder_t *videoEncoder_ = nullptr;
	obs_encoder_t *audioEncoder_ = nullptr;

	bool bufferActive_ = false;
	bool playing_ = false;
	bool previewPending_ = false;
	bool followPlayhead_ = true;

	uint64_t previewRequestId_ = 0;
	qint64 bufferStart_ = 0;
	qint64 bufferEnd_ = 0;
	qint64 bufferBytes_ = 0;
	qint64 playhead_ = 0;

	qint64 playStartUsec_ = 0;
	qint64 playEndUsec_ = 0;
	uint64_t playStartNs_ = 0;

	int lastExportState_ = REPLAY_EXPORT_IDLE;
};

ReplayDock::ReplayDock(QWidget *parent) : QWidget(parent)
{
	buildUi();

	timer_ = new QTimer(this);
	connect(timer_, &QTimer::timeout, this, [this]() { onTimer(); });
	timer_->start(50);

	rebuildSelectionList();
	updateControls();
}

ReplayDock::~ReplayDock()
{
	if (timer_)
		timer_->stop();

	if (output_) {
		if (playing_) {
			uint8_t stack[128];
			calldata_t cd;
			calldata_init_fixed(&cd, stack, sizeof(stack));
			proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_PLAYER_STOP, &cd);
			calldata_free(&cd);
			playing_ = false;
		}

		obs_output_stop(output_);
		obs_output_release(output_);
		output_ = nullptr;
	}

	if (videoEncoder_) {
		obs_encoder_release(videoEncoder_);
		videoEncoder_ = nullptr;
	}
	if (audioEncoder_) {
		obs_encoder_release(audioEncoder_);
		audioEncoder_ = nullptr;
	}
}

void ReplayDock::buildUi()
{
	setMinimumWidth(380);

	auto *root = new QVBoxLayout(this);
	root->setContentsMargins(8, 8, 8, 8);
	root->setSpacing(6);

	preview_ = new ReplayPreview(this);
	root->addWidget(preview_, 1);

	timeline_ = new ReplayTimeline(this);
	timeline_->setMinimumHeight(72);
	root->addWidget(timeline_);

	timeline_->setOnPlayheadChanged([this](qint64 usec) {
		if (playing_)
			stopPlayback();
		followPlayhead_ = false;
		playhead_ = usec;
		requestPreview(usec);
	});
	timeline_->setOnSelectionsChanged([this]() {
		rebuildSelectionList();
		updateControls();
	});

	auto *hint = new QLabel(T("ReplayPro.TimelineHint"), this);
	hint->setWordWrap(true);
	hint->setStyleSheet("color: palette(mid);");
	root->addWidget(hint);

	auto *controlRow = new QHBoxLayout();
	startButton_ = new QPushButton(T("ReplayPro.Start"), this);
	playButton_ = new QPushButton(T("ReplayPro.Play"), this);
	statusLabel_ = new QLabel(T("ReplayPro.Inactive"), this);
	statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	controlRow->addWidget(startButton_);
	controlRow->addWidget(playButton_);
	controlRow->addWidget(statusLabel_, 1);
	root->addLayout(controlRow);

	connect(startButton_, &QPushButton::clicked, this, [this]() { toggleBuffer(); });
	connect(playButton_, &QPushButton::clicked, this, [this]() { togglePlayback(); });

	auto *limitRow = new QHBoxLayout();
	limitRow->addWidget(new QLabel(T("ReplayPro.MaxTime"), this));
	maxTimeSpin_ = new QSpinBox(this);
	maxTimeSpin_->setRange(1, 24 * 60 * 60);
	maxTimeSpin_->setValue(60);
	maxTimeSpin_->setKeyboardTracking(false);
	limitRow->addWidget(maxTimeSpin_);

	applyButton_ = new QPushButton(T("ReplayPro.Apply"), this);
	limitRow->addWidget(applyButton_);
	limitRow->addStretch(1);
	root->addLayout(limitRow);

	connect(applyButton_, &QPushButton::clicked, this, [this]() { applyLimits(); });

	auto *selectionTitleRow = new QHBoxLayout();
	selectionTitleRow->addWidget(new QLabel(T("ReplayPro.Selections"), this));
	selectionTitleRow->addStretch(1);
	clearButton_ = new QPushButton(T("ReplayPro.Clear"), this);
	selectionTitleRow->addWidget(clearButton_);
	root->addLayout(selectionTitleRow);

	connect(clearButton_, &QPushButton::clicked, this, [this]() {
		timeline_->clearSelections();
		rebuildSelectionList();
		updateControls();
	});

	selectionList_ = new QListWidget(this);
	selectionList_->setMaximumHeight(84);
	selectionList_->setSelectionMode(QAbstractItemView::NoSelection);
	selectionList_->setFocusPolicy(Qt::NoFocus);
	root->addWidget(selectionList_);

	auto *exportRow = new QHBoxLayout();
	exportSeparateButton_ = new QPushButton(T("ReplayPro.ExportSeparate"), this);
	exportMergeButton_ = new QPushButton(T("ReplayPro.ExportMerge"), this);
	exportStatusLabel_ = new QLabel(this);
	exportStatusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	exportRow->addWidget(exportSeparateButton_);
	exportRow->addWidget(exportMergeButton_);
	exportRow->addWidget(exportStatusLabel_, 1);
	root->addLayout(exportRow);

	connect(exportSeparateButton_, &QPushButton::clicked, this,
		[this]() { exportSelections(REPLAY_EXPORT_MODE_SEPARATE); });
	connect(exportMergeButton_, &QPushButton::clicked, this,
		[this]() { exportSelections(REPLAY_EXPORT_MODE_MERGE); });
}

void ReplayDock::ensureOutput()
{
	if (output_)
		return;

	QString directory = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
	if (directory.isEmpty())
		directory = QDir::homePath();
	directory = QDir(directory).filePath("OBS Replay Pro");

	obs_data_t *settings = obs_data_create();
	obs_data_set_string(settings, "directory", directory.toUtf8().constData());
	obs_data_set_string(settings, "format", "%CCYY-%MM-%DD %hh-%mm-%ss");
	obs_data_set_string(settings, "extension", "mp4");
	obs_data_set_int(settings, "max_time_sec", maxTimeSpin_->value());
	output_ = obs_output_create(kOutputId, kOutputName, settings, nullptr);
	obs_data_release(settings);

	if (!output_) {
		blog(LOG_WARNING, "[obs-replay-pro] failed to create the replay output");
		return;
	}

	bindEncoders();
}

/* Reuses the encoders of a running OBS output when there is one, so the buffer
 * records in exactly the format OBS is already producing (H.264/HEVC/AV1 and
 * the matching audio codec). Falls back to a private x264/AAC pair when OBS
 * has no output active. The preview decoder reads the codec from whichever
 * encoder ends up bound, so it always matches the encoded packets. */
void ReplayDock::bindEncoders()
{
	obs_encoder_t *video = nullptr;
	obs_encoder_t *audio = nullptr;

	obs_output_t *source = obs_frontend_get_recording_output();
	if (!source)
		source = obs_frontend_get_streaming_output();

	if (source) {
		video = obs_encoder_get_ref(obs_output_get_video_encoder(source));
		audio = obs_encoder_get_ref(obs_output_get_audio_encoder(source, 0));
		obs_output_release(source);
	}

	if (video) {
		const char *codec = obs_encoder_get_codec(video);
		blog(LOG_INFO, "[obs-replay-pro] using the OBS output video encoder (%s)", codec ? codec : "unknown");
	} else {
		obs_data_t *videoSettings = obs_data_create();
		obs_data_set_string(videoSettings, "rate_control", "CBR");
		obs_data_set_int(videoSettings, "bitrate", 8000);
		obs_data_set_int(videoSettings, "keyint_sec", 2);
		obs_data_set_string(videoSettings, "preset", "veryfast");
		video = obs_video_encoder_create("obs_x264", "obs-replay-pro-video", videoSettings, nullptr);
		obs_data_release(videoSettings);

		if (video)
			obs_encoder_set_video(video, obs_get_video());
		else
			blog(LOG_WARNING, "[obs-replay-pro] failed to create the x264 encoder");
	}

	if (audio) {
		const char *codec = obs_encoder_get_codec(audio);
		blog(LOG_INFO, "[obs-replay-pro] using the OBS output audio encoder (%s)", codec ? codec : "unknown");
	} else {
		obs_data_t *audioSettings = obs_data_create();
		obs_data_set_int(audioSettings, "bitrate", 160);
		audio = obs_audio_encoder_create("ffmpeg_aac", "obs-replay-pro-audio", audioSettings, 0, nullptr);
		obs_data_release(audioSettings);

		if (audio)
			obs_encoder_set_audio(audio, obs_get_audio());
		else
			blog(LOG_WARNING, "[obs-replay-pro] failed to create the AAC encoder");
	}

	/* Keep one reference of our own and drop the previous one. */
	if (video) {
		if (videoEncoder_ != video) {
			obs_encoder_release(videoEncoder_);
			videoEncoder_ = video;
		} else {
			obs_encoder_release(video);
		}
	}

	if (audio) {
		if (audioEncoder_ != audio) {
			obs_encoder_release(audioEncoder_);
			audioEncoder_ = audio;
		} else {
			obs_encoder_release(audio);
		}
	}

	if (videoEncoder_)
		obs_output_set_video_encoder(output_, videoEncoder_);
	if (audioEncoder_)
		obs_output_set_audio_encoder(output_, audioEncoder_, 0);
}

void ReplayDock::toggleBuffer()
{
	ensureOutput();
	if (!output_)
		return;

	if (obs_output_active(output_)) {
		stopPlayback();
		obs_output_stop(output_);
	} else {
		bindEncoders();
		applyLimits();
		followPlayhead_ = true;
		if (!obs_output_start(output_))
			blog(LOG_WARNING, "[obs-replay-pro] failed to start the replay buffer");
	}

	updateControls();
}

void ReplayDock::applyLimits()
{
	ensureOutput();
	if (!output_)
		return;

	uint8_t stack[128];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "max_time_sec", maxTimeSpin_->value());
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_SET_LIMITS, &cd);
	calldata_free(&cd);
}

void ReplayDock::togglePlayback()
{
	if (playing_) {
		stopPlayback();
		seekTo(currentPlayhead());
		return;
	}

	if (!bufferActive_ || bufferEnd_ <= bufferStart_)
		return;

	qint64 start = playhead_;
	if (start < bufferStart_ || start >= bufferEnd_)
		start = bufferStart_;

	uint8_t stack[128];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "time_usec", start);
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_PLAYER_START, &cd);
	const int accepted = (int)calldata_int(&cd, "accepted");
	calldata_free(&cd);

	if (!accepted)
		return;

	playing_ = true;
	followPlayhead_ = false;
	playStartUsec_ = start;
	playEndUsec_ = bufferEnd_;
	playStartNs_ = os_gettime_ns();
	timer_->setInterval(16);
	updateControls();
}

void ReplayDock::stopPlayback()
{
	if (!playing_)
		return;

	playing_ = false;

	if (output_) {
		uint8_t stack[128];
		calldata_t cd;
		calldata_init_fixed(&cd, stack, sizeof(stack));
		proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_PLAYER_STOP, &cd);
		calldata_free(&cd);
	}

	timer_->setInterval(50);
	updateControls();
}

void ReplayDock::onTimer()
{
	refreshBufferState();
	pollExportStatus();

	if (playing_) {
		advancePlayback();
	} else if (previewPending_) {
		updatePreviewFrame();
	}

	updateControls();
}

void ReplayDock::refreshBufferState()
{
	const bool active = output_ && obs_output_active(output_);

	if (active != bufferActive_) {
		bufferActive_ = active;

		if (active) {
			followPlayhead_ = true;
			bufferStart_ = 0;
			bufferEnd_ = 0;
			bufferBytes_ = 0;
			playhead_ = 0;
			timeline_->setRange(0, 0);
			preview_->clearImage();
			previewPending_ = false;
			lastExportState_ = REPLAY_EXPORT_IDLE;
			exportStatusLabel_->clear();
		} else {
			stopPlayback();
			preview_->clearImage();
			previewPending_ = false;
			bufferStart_ = 0;
			bufferEnd_ = 0;
			bufferBytes_ = 0;
			playhead_ = 0;
			timeline_->setRange(0, 0);
			timeline_->setPlayhead(0);
			exportStatusLabel_->clear();
		}

		updateControls();
	}

	if (!active) {
		statusLabel_->setText(T("ReplayPro.Inactive"));
		return;
	}

	uint8_t stack[320];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_GET_INFO, &cd);

	const qint64 start = (qint64)calldata_int(&cd, "start_time_usec");
	const qint64 end = (qint64)calldata_int(&cd, "end_time_usec");
	bufferBytes_ = (qint64)calldata_int(&cd, "bytes");
	calldata_free(&cd);

	bufferStart_ = start;
	bufferEnd_ = end;

	if (end > start) {
		timeline_->setRange(start, end);
		if (followPlayhead_) {
			playhead_ = end;
			timeline_->setPlayhead(end);
		} else if (playhead_ < start) {
			playhead_ = start;
			timeline_->setPlayhead(start);
		}
	} else {
		timeline_->setRange(0, 0);
	}

	const QString buffered = QString("%1 %2").arg(T("ReplayPro.Buffered"), formatDuration(end - start));
	statusLabel_->setText(QString("%1 · %2 · %3").arg(T("ReplayPro.Active"), buffered, formatBytes(bufferBytes_)));
}

void ReplayDock::pollExportStatus()
{
	if (!output_)
		return;

	uint8_t stack[128];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_GET_EXPORT_STATUS, &cd);
	const int state = (int)calldata_int(&cd, "state");
	const int error = (int)calldata_int(&cd, "error");
	calldata_free(&cd);

	if (state == lastExportState_)
		return;

	lastExportState_ = state;

	switch (state) {
	case REPLAY_EXPORT_RUNNING:
		exportStatusLabel_->setText(T("ReplayPro.Exporting"));
		break;
	case REPLAY_EXPORT_DONE:
		exportStatusLabel_->setText(T("ReplayPro.ExportDone"));
		break;
	case REPLAY_EXPORT_FAILED:
		showExportError(error);
		break;
	case REPLAY_EXPORT_IDLE:
	default:
		break;
	}

	updateControls();
}

void ReplayDock::updatePreviewFrame()
{
	int status = REPLAY_FRAME_FAILED;
	int width = 0;
	int height = 0;
	size_t size = 0;

	if (!callFrameCopy(output_, previewRequestId_, nullptr, 0, &status, &width, &height, &size)) {
		if (status != REPLAY_FRAME_PENDING)
			previewPending_ = false;
		return;
	}

	if (width <= 0 || height <= 0 || size == 0) {
		previewPending_ = false;
		return;
	}

	QImage image(width, height, QImage::Format_RGBA8888);
	if ((size_t)image.sizeInBytes() < size) {
		previewPending_ = false;
		return;
	}

	if (!callFrameCopy(output_, previewRequestId_, image.bits(), (size_t)image.sizeInBytes(), &status, &width,
			   &height, &size)) {
		return;
	}

	previewPending_ = false;
	preview_->setImage(image);
}

void ReplayDock::advancePlayback()
{
	const qint64 elapsedUsec = (qint64)((os_gettime_ns() - playStartNs_) / 1000);
	const qint64 target = playStartUsec_ + elapsedUsec;

	int status = REPLAY_PLAYBACK_FAILED;
	int width = 0;
	int height = 0;
	size_t size = 0;
	int64_t dts = 0;

	if (!callNextPlaybackFrame(output_, nullptr, 0, target, &status, &width, &height, &size, &dts)) {
		if (status == REPLAY_PLAYBACK_END) {
			const qint64 end = playEndUsec_;
			stopPlayback();
			seekTo(end);
		} else if (status == REPLAY_PLAYBACK_FAILED) {
			stopPlayback();
		}
		return;
	}

	if (dts >= playEndUsec_) {
		const qint64 end = playEndUsec_;
		stopPlayback();
		seekTo(end);
		return;
	}

	/* The frame is decoded but not due yet; keep it queued. */
	if (dts > target)
		return;

	if (width <= 0 || height <= 0 || size == 0)
		return;

	QImage image(width, height, QImage::Format_RGBA8888);
	if ((size_t)image.sizeInBytes() < size)
		return;

	if (!callNextPlaybackFrame(output_, image.bits(), (size_t)image.sizeInBytes(), target, &status, &width,
				   &height, &size, &dts)) {
		return;
	}

	preview_->setImage(image);
	playhead_ = dts;
	timeline_->setPlayhead(dts);
}

void ReplayDock::requestPreview(qint64 usec)
{
	previewPending_ = false;

	if (!output_ || !obs_output_active(output_)) {
		preview_->clearImage();
		return;
	}

	const uint64_t requestId = ++previewRequestId_;

	uint8_t stack[160];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "time_usec", usec);
	calldata_set_int(&cd, "request_id", (long long)requestId);
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_REQUEST_FULL_FRAME, &cd);
	const int accepted = (int)calldata_int(&cd, "accepted");
	calldata_free(&cd);

	previewPending_ = accepted != 0;
}

void ReplayDock::seekTo(qint64 usec)
{
	followPlayhead_ = false;
	playhead_ = usec;
	timeline_->setPlayhead(usec);
	requestPreview(usec);
}

void ReplayDock::exportSelections(int mode)
{
	if (!output_)
		return;

	if (!obs_output_active(output_)) {
		exportStatusLabel_->setText(T("ReplayPro.ExportInactive"));
		return;
	}

	const QVector<ReplaySelection> &selections = timeline_->selections();
	if (selections.isEmpty())
		return;

	std::vector<int64_t> ranges;
	ranges.reserve((size_t)selections.size() * 2);
	for (const ReplaySelection &selection : selections) {
		ranges.push_back(selection.startUsec);
		ranges.push_back(selection.endUsec);
	}

	uint8_t stack[192];
	calldata_t cd;
	calldata_init_fixed(&cd, stack, sizeof(stack));
	calldata_set_int(&cd, "count", selections.size());
	calldata_set_ptr(&cd, "ranges", ranges.data());
	calldata_set_int(&cd, "mode", mode);
	proc_handler_call(obs_output_get_proc_handler(output_), REPLAY_PROC_EXPORT_SELECTIONS, &cd);
	const int result = (int)calldata_int(&cd, "result");
	calldata_free(&cd);

	if (result != REPLAY_EXPORT_ERR_NONE) {
		showExportError(result);
		updateControls();
		return;
	}

	lastExportState_ = REPLAY_EXPORT_RUNNING;
	exportStatusLabel_->setText(T("ReplayPro.Exporting"));
	updateControls();
}

void ReplayDock::rebuildSelectionList()
{
	if (!selectionList_)
		return;

	selectionList_->clear();

	const QVector<ReplaySelection> &selections = timeline_->selections();
	if (selections.isEmpty()) {
		selectionList_->addItem(T("ReplayPro.NoSelections"));
		return;
	}

	for (int i = 0; i < selections.size(); ++i) {
		const ReplaySelection &selection = selections.at(i);
		selectionList_->addItem(T("ReplayPro.Selection")
						.arg(i + 1)
						.arg(formatDuration(selection.startUsec))
						.arg(formatDuration(selection.endUsec)));
	}
}

void ReplayDock::updateControls()
{
	if (startButton_)
		startButton_->setText(bufferActive_ ? T("ReplayPro.Stop") : T("ReplayPro.Start"));
	if (playButton_) {
		playButton_->setText(playing_ ? T("ReplayPro.Pause") : T("ReplayPro.Play"));
		playButton_->setEnabled(bufferActive_ && bufferEnd_ > bufferStart_);
	}

	if (timeline_)
		timeline_->setEnabled(bufferActive_);

	const bool exporting = lastExportState_ == REPLAY_EXPORT_RUNNING;
	const bool hasSelections = timeline_ && !timeline_->selections().isEmpty();
	if (exportSeparateButton_)
		exportSeparateButton_->setEnabled(bufferActive_ && hasSelections && !exporting);
	if (exportMergeButton_)
		exportMergeButton_->setEnabled(bufferActive_ && hasSelections && !exporting);
	if (clearButton_)
		clearButton_->setEnabled(!hasSelections ? false : !exporting);
}

void ReplayDock::showExportError(int error)
{
	exportStatusLabel_->setText(exportErrorText(error));
}

namespace {

ReplayDock *g_dock = nullptr;

} // namespace

void replay_dock_register(void)
{
	if (g_dock)
		return;

	g_dock = new ReplayDock();
	const char *title = obs_module_text("ReplayPro.DockTitle");
	if (!obs_frontend_add_dock_by_id(kDockId, title, g_dock)) {
		blog(LOG_WARNING, "[obs-replay-pro] the frontend rejected the replay dock");
		delete g_dock;
		g_dock = nullptr;
	}
}

void replay_dock_unregister(void)
{
	if (!g_dock)
		return;

	/* The frontend owns the widget once the dock was added; removing the dock
	 * deletes both the QDockWidget and this widget. */
	obs_frontend_remove_dock(kDockId);
	g_dock = nullptr;
}
