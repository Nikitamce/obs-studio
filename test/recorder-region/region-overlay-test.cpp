#include "BandicamRegionOverlay.hpp"

#include <QApplication>
#include <QScreen>
#include <QSignalSpy>
#include <QtTest/QTest>

#include <limits>

using BandicamRegionGeometry::ToPhysical;

class RecorderRegionTest : public QObject {
	Q_OBJECT

private slots:
	void physicalEdges()
	{
		for (qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
			for (QSize native : {QSize(2560, 1440), QSize(1080, 1920), QSize(1366, 768)}) {
				const QRect display(QPoint(-native.width(), -120), native / dpr);
				QCOMPARE(ToPhysical(display, display, dpr, native), QRect(QPoint(), native));
				for (int x = 1; x < display.width(); x++) {
					QRect left = display;
					left.setWidth(x);
					QRect right = display;
					right.setLeft(left.right() + 1);
					const QRect a = ToPhysical(left, display, dpr, native);
					const QRect b = ToPhysical(right, display, dpr, native);
					QCOMPARE(a.x(), 0);
					QCOMPARE(a.width(), qRound(x * dpr));
					QCOMPARE(a.right() + 1, b.left());
					QCOMPARE(b.right() + 1, native.width());
				}
			}
		}

		// If size and position are rounded independently, this selection is a pixel too wide.
		const QRect screen(-1920, -180, 1280, 720);
		const QSize native(1920, 1080);
		QCOMPARE(ToPhysical(QRect(-1919, -179, 25, 25), screen, 1.5, native), QRect(2, 2, 37, 37));
		QVERIFY(ToPhysical(QRect(-650, 100, 30, 50), screen, 1.5, native).isEmpty());
		QVERIFY(ToPhysical({}, screen, 1.5, native).isEmpty());
		QVERIFY(ToPhysical(screen, screen, 0, native).isEmpty());
		QVERIFY(ToPhysical(screen, screen, std::numeric_limits<qreal>::quiet_NaN(), native).isEmpty());
		QVERIFY(ToPhysical(screen, screen, 1.5, {}).isEmpty());
		QVERIFY(ToPhysical(screen, screen, 1.5, native.transposed()).isEmpty());
	}

	void selectAndCancel()
	{
		qRegisterMetaType<QScreen *>();
		QCOMPARE(QGuiApplication::screens().size(), 2);
		auto *left = QGuiApplication::screenAt(QPoint(-2540, -150));
		QVERIFY(left);
		QCOMPARE(left->devicePixelRatio(), 1.5);
		BandicamRegionSelector selector;
		QSignalSpy selected(&selector, &BandicamRegionSelector::regionSelected);
		QSignalSpy canceled(&selector, &BandicamRegionSelector::canceled);
		for (QScreen *screen : QGuiApplication::screens()) {
			selector.BeginSelection();
			QApplication::processEvents();
			BandicamRegionSelector *window = nullptr;
			for (QWidget *widget : QApplication::topLevelWidgets()) {
				auto *candidate = qobject_cast<BandicamRegionSelector *>(widget);
				if (candidate && candidate->isVisible() && candidate->screen() == screen) {
					QVERIFY(!window);
					window = candidate;
				}
			}
			QVERIFY(window);
			QCOMPARE(window->geometry(), screen->geometry());
			const QPoint start(50, 100);
			QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
			QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, start + QPoint(8, 8));
			QVERIFY(selected.isEmpty());
			QVERIFY(window->isVisible());
			QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
			QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, QPoint(window->width() + 50, 200));
			QCOMPARE(selected.size(), 1);
			const auto result = selected.takeFirst();
			const QRect expected =
				QRect(start, QPoint(window->width() - 1, 200)).translated(screen->geometry().topLeft());
			QCOMPARE(result.at(0).toRect(), expected);
			QCOMPARE(qvariant_cast<QScreen *>(result.at(1)), screen);
			QVERIFY(!window->isVisible());
			QVERIFY(!selector.isVisible());
			QVERIFY(canceled.isEmpty());
			QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
		}

		selector.BeginSelection();
		QTest::keyClick(&selector, Qt::Key_Escape);
		QVERIFY(selected.isEmpty());
		QCOMPARE(canceled.size(), 1);
		QVERIFY(!selector.isVisible());
		QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

		selector.BeginSelection();
		auto *secondary = selector.findChild<BandicamRegionSelector *>();
		QVERIFY(secondary && secondary->isVisible());
		QTest::mouseClick(secondary, Qt::RightButton);
		QCOMPARE(canceled.size(), 2);
		QVERIFY(!selector.isVisible());
		QVERIFY(!secondary->isVisible());
	}

	void frameToggle()
	{
		const QRect target(QGuiApplication::primaryScreen()->geometry().topLeft() + QPoint(60, 90),
				   QSize(140, 80));
		BandicamRegionFrame frame;
		frame.SetFrameEnabled(false);
		frame.SetTargetRegion(target);
		QVERIFY(!frame.isVisible());
		frame.SetFrameEnabled(true);
		QVERIFY(frame.isVisible());
		QVERIFY(frame.geometry().contains(target));
		frame.SetTargetRegion(QRect(-10, 10, 140, 80));
		QVERIFY(!frame.isVisible());
		frame.SetTargetRegion(target);
		QVERIFY(frame.isVisible());
		frame.SetTargetRegion(QRect(10, 10, 2, 2));
		QVERIFY(!frame.isVisible());
	}
};

QTEST_MAIN(RecorderRegionTest)
#include "region-overlay-test.moc"
