/******************************************************************************
    Bandicam-style interactive screen region selector and floating recording
    frame overlay for OBS Recorder.
******************************************************************************/

#include "BandicamRegionOverlay.hpp"

#include <QApplication>
#include <QCloseEvent>
#include <QCursor>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScreen>
#include <QWindow>

#include <algorithm>
#include <cmath>

#ifdef _WIN32
#include <utility/platform.hpp>
#include <util/base.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

QRect BandicamRegionGeometry::ToPhysical(const QRect &globalLogicalRect, const QRect &screenGeometry, qreal dpr,
					 const QSize &physicalSize)
{
	if (!globalLogicalRect.isValid() || !screenGeometry.contains(globalLogicalRect) || physicalSize.isEmpty() ||
	    !std::isfinite(dpr) || dpr <= 0) {
		return {};
	}

	// Do not crop a different or reconfigured monitor using stale selection coordinates.
	if (std::abs(screenGeometry.width() - physicalSize.width() / dpr) > 1 ||
	    std::abs(screenGeometry.height() - physicalSize.height() / dpr) > 1) {
		return {};
	}

	// Screen positions on Windows stay native even when their logical sizes are scaled.
	// Use half-open edges so adjacent selections have no one-pixel overlap or gap.
	const QRect local = globalLogicalRect.translated(-screenGeometry.topLeft());
	auto edge = [dpr](int value, int logicalExtent, int physicalExtent) {
		if (value == logicalExtent) {
			return physicalExtent;
		}
		return qRound(std::min(value * dpr, qreal(physicalExtent)));
	};
	const int left = edge(local.left(), screenGeometry.width(), physicalSize.width());
	const int top = edge(local.top(), screenGeometry.height(), physicalSize.height());
	const int right = edge(local.x() + local.width(), screenGeometry.width(), physicalSize.width());
	const int bottom = edge(local.y() + local.height(), screenGeometry.height(), physicalSize.height());
	return {left, top, right - left, bottom - top};
}

static QSize SelectionPixelSize(const QRect &globalRect, QScreen *display)
{
	const qreal dpr = display->devicePixelRatio();
	const QRect geometry = display->geometry();
	QSize native = geometry.size() * dpr;
#ifdef _WIN32
	// A rounded Qt extent can be a pixel off when scaled back (1707 × 1.5 vs. 2560).
	if (globalRect.right() == geometry.right() || globalRect.bottom() == geometry.bottom()) {
		const POINT origin{geometry.x(), geometry.y()};
		const HMONITOR monitor = MonitorFromPoint(origin, MONITOR_DEFAULTTONULL);
		MONITORINFO info{};
		info.cbSize = sizeof(info);
		if (monitor && GetMonitorInfoW(monitor, &info)) {
			const auto &bounds = info.rcMonitor;
			native = QSize(bounds.right - bounds.left, bounds.bottom - bounds.top);
		}
	}
#endif
	return BandicamRegionGeometry::ToPhysical(globalRect, geometry, dpr, native).size();
}

BandicamRegionSelector::BandicamRegionSelector(QWidget *parent)
	: QWidget(parent, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool)
{
	setAttribute(Qt::WA_TranslucentBackground, true);
	setAttribute(Qt::WA_NoSystemBackground, true);
	setMouseTracking(true);
	setCursor(Qt::CrossCursor);

	presetBar = new QWidget(this);
	presetBar->setObjectName(QStringLiteral("bandicamRegionPresetBar"));
	presetBar->setCursor(Qt::ArrowCursor);
	presetBar->setStyleSheet(QStringLiteral(
		"QWidget#bandicamRegionPresetBar { background: rgba(20, 22, 27, 238); border: 1px solid #3a404d; "
		"border-radius: 10px; }"
		"QLabel { color: #d6dbe4; font-size: 12px; font-weight: 600; padding: 0 6px; }"
		"QPushButton { background: #2c303a; color: #f2f4f8; border: 1px solid #454c5b; border-radius: 6px; "
		"padding: 5px 10px; font-size: 12px; font-weight: 600; }"
		"QPushButton:hover { background: #3b4252; border-color: #6382b8; }"
		"QPushButton#cancelBtn { background: #5a262c; border-color: #8c3d45; }"
		"QPushButton#cancelBtn:hover { background: #753038; }"));

	auto *layout = new QHBoxLayout(presetBar);
	layout->setContentsMargins(10, 7, 10, 7);
	layout->setSpacing(6);

	auto *hint = new QLabel(QStringLiteral("Выделите область экрана:"), presetBar);
	layout->addWidget(hint);

	auto addPreset = [this, layout](const QString &label, int w, int h) {
		auto *btn = new QPushButton(label, presetBar);
		connect(btn, &QPushButton::clicked, this, [this, w, h]() { ApplyPresetSize(w, h); });
		layout->addWidget(btn);
	};

	addPreset(QStringLiteral("1920×1080"), 1920, 1080);
	addPreset(QStringLiteral("1280×720"), 1280, 720);
	addPreset(QStringLiteral("854×480"), 854, 480);

	auto *fullBtn = new QPushButton(QStringLiteral("Весь экран"), presetBar);
	connect(fullBtn, &QPushButton::clicked, this, &BandicamRegionSelector::SelectFullCurrentScreen);
	layout->addWidget(fullBtn);

	auto *cancelBtn = new QPushButton(QStringLiteral("Отмена (Esc)"), presetBar);
	cancelBtn->setObjectName(QStringLiteral("cancelBtn"));
	connect(cancelBtn, &QPushButton::clicked, this, &BandicamRegionSelector::CancelSelection);
	connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this](QScreen *display) {
		if (display == selectionScreen) {
			CancelSelection();
		}
	});
	layout->addWidget(cancelBtn);
}

void BandicamRegionSelector::BeginSelection()
{
	hide();
	QScreen *initial = QGuiApplication::screenAt(QCursor::pos());
	if (!initial) {
		initial = QGuiApplication::primaryScreen();
	}
	if (!initial) {
		emit canceled();
		return;
	}

	// A single window spanning multiple displays has only one DPR. Give each screen its
	// own native window and keep the whole drag on the display where it started.
	ShowOnScreen(initial);
	for (QScreen *display : QGuiApplication::screens()) {
		if (display == initial) {
			continue;
		}

		auto *other = new BandicamRegionSelector(this);
		otherSelectors.append(other);
		other->setAttribute(Qt::WA_ShowWithoutActivating);
		connect(other, &BandicamRegionSelector::canceled, this, &BandicamRegionSelector::CancelSelection);
		connect(other, &BandicamRegionSelector::regionSelected, this,
			[this](const QRect &area, QScreen *screen) {
				hide();
				emit regionSelected(area, screen);
			});
		other->ShowOnScreen(display);
	}
	raise();
	activateWindow();
	setFocus();
#ifdef _WIN32
	if (HWND hwnd = reinterpret_cast<HWND>(winId())) {
		SetForegroundWindow(hwnd);
	}
#endif
}

void BandicamRegionSelector::ShowOnScreen(QScreen *display)
{
	selectionScreen = display;
	setScreen(display);
	setGeometry(display->geometry());
	geometryChanged = connect(display, &QScreen::geometryChanged, this, &BandicamRegionSelector::CancelSelection);
	presetBar->adjustSize();
	presetBar->move(std::max(0, (width() - presetBar->width()) / 2), 20);
	show();
}

void BandicamRegionSelector::hideEvent(QHideEvent *event)
{
	disconnect(geometryChanged);
	selectionScreen.clear();
	dragging = false;
	for (auto *other : otherSelectors) {
		other->hide();
		other->deleteLater();
	}
	otherSelectors.clear();
	QWidget::hideEvent(event);
}

void BandicamRegionSelector::CancelSelection()
{
	if (selectionScreen) {
		hide();
		emit canceled();
	}
}

QRect BandicamRegionSelector::CurrentSelectionRect() const
{
	return dragging ? QRect(dragStart, dragCurrent).normalized().intersected(rect()) : QRect();
}

void BandicamRegionSelector::ApplyPresetSize(int width, int height)
{
	if (!selectionScreen) {
		return;
	}
	const qreal dpr = selectionScreen->devicePixelRatio();
	const QSize logical = (QSize(width, height) / dpr).boundedTo(rect().size());
	QRect area(QPoint(), logical);
	area.moveCenter(rect().center());
	FinalizeSelection(area);
}

void BandicamRegionSelector::SelectFullCurrentScreen()
{
	FinalizeSelection(rect());
}

void BandicamRegionSelector::FinalizeSelection(const QRect &localRect)
{
	if (!selectionScreen || localRect.width() < 24 || localRect.height() < 24) {
		return;
	}
	QScreen *display = selectionScreen;
	const QRect area = localRect.translated(display->geometry().topLeft());
	if (!display->geometry().contains(area)) {
		CancelSelection();
		return;
	}
	hide();
	emit regionSelected(area, display);
}

void BandicamRegionSelector::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);

	const QRect sel = CurrentSelectionRect();

	QPainterPath dimPath;
	dimPath.addRect(rect());
	if (!sel.isEmpty()) {
		QPainterPath cutout;
		cutout.addRect(sel);
		dimPath = dimPath.subtracted(cutout);
	}
	p.fillPath(dimPath, QColor(12, 14, 18, 145));

	if (sel.isEmpty()) {
		const QPoint cursorLocal = mapFromGlobal(QCursor::pos());
		p.setPen(QPen(QColor(59, 130, 246, 140), 1, Qt::DashLine));
		p.drawLine(cursorLocal.x(), 0, cursorLocal.x(), height());
		p.drawLine(0, cursorLocal.y(), width(), cursorLocal.y());
		return;
	}

	// Crisp Bandicam-style green selection border + corner L-brackets
	p.setPen(QPen(QColor("#22c55e"), 2));
	p.setBrush(Qt::NoBrush);
	p.drawRect(sel.adjusted(0, 0, -1, -1));

	const int cornerLen = std::min({18, sel.width() / 3, sel.height() / 3});
	p.setPen(QPen(QColor("#4ade80"), 4, Qt::SolidLine, Qt::SquareCap));
	// Top-left
	p.drawLine(sel.left(), sel.top(), sel.left() + cornerLen, sel.top());
	p.drawLine(sel.left(), sel.top(), sel.left(), sel.top() + cornerLen);
	// Top-right
	p.drawLine(sel.right() - cornerLen, sel.top(), sel.right(), sel.top());
	p.drawLine(sel.right(), sel.top(), sel.right(), sel.top() + cornerLen);
	// Bottom-left
	p.drawLine(sel.left(), sel.bottom(), sel.left() + cornerLen, sel.bottom());
	p.drawLine(sel.left(), sel.bottom() - cornerLen, sel.left(), sel.bottom());
	// Bottom-right
	p.drawLine(sel.right() - cornerLen, sel.bottom(), sel.right(), sel.bottom());
	p.drawLine(sel.right(), sel.bottom() - cornerLen, sel.right(), sel.bottom());

	// Physical pixel readout pill
	if (!selectionScreen) {
		return;
	}
	const QSize pixels = SelectionPixelSize(sel.translated(selectionScreen->geometry().topLeft()), selectionScreen);
	const QString dimText = QStringLiteral("%1 × %2 px").arg(pixels.width()).arg(pixels.height());

	QFont f = font();
	f.setBold(true);
	f.setPointSize(10);
	p.setFont(f);
	const QFontMetrics fm(f);
	const QSize textSize = fm.size(Qt::TextSingleLine, dimText);
	const int pillW = textSize.width() + 20;
	const int pillH = textSize.height() + 10;

	int pillX = sel.left();
	int pillY = sel.top() - pillH - 8;
	if (pillY < 8) {
		pillY = sel.top() + 8;
	}
	if (pillX + pillW > width() - 8) {
		pillX = width() - pillW - 8;
	}

	const QRect pillRect(pillX, pillY, pillW, pillH);
	p.setPen(QPen(QColor("#22c55e"), 1));
	p.setBrush(QColor(20, 22, 27, 235));
	p.drawRoundedRect(pillRect, 6, 6);
	p.setPen(QColor("#f8fafc"));
	p.drawText(pillRect, Qt::AlignCenter, dimText);
}

void BandicamRegionSelector::mousePressEvent(QMouseEvent *event)
{
	if (event->button() == Qt::RightButton) {
		CancelSelection();
		return;
	}
	if (event->button() != Qt::LeftButton) {
		return;
	}

	if (presetBar && presetBar->geometry().contains(event->pos())) {
		return;
	}

	dragging = true;
	dragStart = event->pos();
	dragCurrent = event->pos();
	update();
}

void BandicamRegionSelector::mouseMoveEvent(QMouseEvent *event)
{
	if (dragging) {
		dragCurrent = event->pos();
	}
	update();
}

void BandicamRegionSelector::mouseReleaseEvent(QMouseEvent *event)
{
	if (event->button() != Qt::LeftButton || !dragging) {
		return;
	}

	dragCurrent = event->pos();
	const QRect sel = CurrentSelectionRect();
	dragging = false;
	update();
	FinalizeSelection(sel);
}

void BandicamRegionSelector::keyPressEvent(QKeyEvent *event)
{
	if (event->key() == Qt::Key_Escape) {
		CancelSelection();
		return;
	}
	if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
		const QRect sel = CurrentSelectionRect();
		if (sel.width() >= 24 && sel.height() >= 24) {
			FinalizeSelection(sel);
		}
		return;
	}
	QWidget::keyPressEvent(event);
}

void BandicamRegionSelector::closeEvent(QCloseEvent *event)
{
	event->ignore();
	CancelSelection();
}

// ============================================================================
// BandicamRegionFrame: Click-through floating border around the capture area
// ============================================================================

BandicamRegionFrame::BandicamRegionFrame(QWidget *parent)
	: QWidget(parent, Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool |
				  Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus)
{
	setAttribute(Qt::WA_TranslucentBackground, true);
	setAttribute(Qt::WA_TransparentForMouseEvents, true);
	setAttribute(Qt::WA_ShowWithoutActivating, true);
	connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this](QScreen *display) {
		if (display == targetScreen) {
			SetTargetRegion({});
		}
	});
}

void BandicamRegionFrame::SetTargetRegion(const QRect &globalLogicalRect)
{
	disconnect(geometryChanged);
	targetRect = globalLogicalRect;
	targetScreen = targetRect.isValid() ? QGuiApplication::screenAt(targetRect.center()) : nullptr;
	if (targetScreen) {
		geometryChanged = connect(targetScreen, &QScreen::geometryChanged, this, [this]() {
			// A saved rectangle must never silently follow a changed display.
			SetTargetRegion({});
		});
	}
	UpdateFrame();
}

void BandicamRegionFrame::SetState(State state, const QString &statusText)
{
	currentState = state;
	bannerText = statusText;
	if (isVisible()) {
		update();
	}
}

void BandicamRegionFrame::SetFrameEnabled(bool enabled)
{
	frameEnabled = enabled;
	UpdateFrame();
}

void BandicamRegionFrame::UpdateFrame()
{
	if (!frameEnabled || !targetScreen || targetRect.width() < 24 || targetRect.height() < 24 ||
	    !targetScreen->geometry().contains(targetRect)) {
		hide();
		return;
	}

	const int pad = kBorderThickness + kOuterMargin;
	const QRect outer(targetRect.left() - pad, targetRect.top() - pad - kTopBannerHeight,
			  targetRect.width() + pad * 2, targetRect.height() + pad * 2 + kTopBannerHeight);
	setScreen(targetScreen);
	setGeometry(outer);
	if (!ExcludeFromCapture()) {
		hide();
		return;
	}
	show();
	update();
}

bool BandicamRegionFrame::ExcludeFromCapture()
{
#ifdef _WIN32
	// WDA_EXCLUDEFROMCAPTURE becomes a black rectangle on pre-2004 Windows.
	// Leave the overlay hidden on failure rather than recording a misleading frame.
	if (!SetDisplayAffinitySupported()) {
		blog(LOG_WARNING, "[Recorder] Region frame hidden: capture exclusion is unsupported");
		return false;
	}
	HWND hwnd = reinterpret_cast<HWND>(winId());
	if (!hwnd || !windowHandle()) {
		blog(LOG_WARNING, "[Recorder] Region frame hidden: no native window");
		return false;
	}
	windowHandle()->setProperty("isOBSRecorderFrame", true);
	if (!SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE)) {
		const DWORD error = GetLastError();
		blog(LOG_WARNING, "[Recorder] Region frame hidden: SetWindowDisplayAffinity failed (%lu)", error);
		return false;
	}
	DWORD affinity = WDA_NONE;
	if (!GetWindowDisplayAffinity(hwnd, &affinity) || affinity != WDA_EXCLUDEFROMCAPTURE) {
		blog(LOG_WARNING, "[Recorder] Region frame hidden: capture exclusion could not be verified");
		return false;
	}
#endif
	return true;
}

void BandicamRegionFrame::paintEvent(QPaintEvent *)
{
	if (!targetRect.isValid()) {
		return;
	}

	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);

	QColor accent("#22c55e");
	QString label = bannerText;
	if (currentState == State::Recording) {
		accent = QColor("#ef4444");
		if (label.isEmpty()) {
			label = QStringLiteral("● REC");
		}
	} else if (currentState == State::Paused) {
		accent = QColor("#f59e0b");
		if (label.isEmpty()) {
			label = QStringLiteral("Ⅱ ПАУЗА");
		}
	} else if (label.isEmpty()) {
		if (!targetScreen) {
			return;
		}
		const QSize pixels = SelectionPixelSize(targetRect, targetScreen);
		label = QStringLiteral("Область %1×%2").arg(pixels.width()).arg(pixels.height());
	}

	const int pad = kBorderThickness + kOuterMargin;
	const QRect frameRect(pad - kBorderThickness, kTopBannerHeight + pad - kBorderThickness,
			      targetRect.width() + kBorderThickness * 2, targetRect.height() + kBorderThickness * 2);

	// Outer dark hairline for visibility on bright backgrounds
	p.setPen(QPen(QColor(0, 0, 0, 180), kBorderThickness + 2));
	p.setBrush(Qt::NoBrush);
	p.drawRect(frameRect);

	// Crisp colored frame
	p.setPen(QPen(accent, kBorderThickness));
	p.drawRect(frameRect);

	// Top status pill outside the recorded rectangle
	QFont f = font();
	f.setBold(true);
	f.setPointSize(9);
	p.setFont(f);
	const QFontMetrics fm(f);
	const int pillW = std::min(frameRect.width(), fm.horizontalAdvance(label) + 20);
	const QRect pillRect(frameRect.left(), 2, std::max(90, pillW), kTopBannerHeight - 2);
	p.setPen(QPen(accent, 1));
	p.setBrush(QColor(20, 22, 27, 232));
	p.drawRoundedRect(pillRect, 6, 6);
	p.setPen(QColor("#f8fafc"));
	p.drawText(pillRect, Qt::AlignCenter, label);
}
