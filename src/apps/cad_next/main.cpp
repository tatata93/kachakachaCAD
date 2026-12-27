//! V2アプリの入口(WP-08)。
//!
//! 画面を出さずに確かめられる道を必ず残す。
//!   --version       : 版だけ出す
//!   --self-test     : 画面を出さずに一通り触って、結果を出す
//!   --manual-state <名前> --snapshot <png> : その状態の絵を保存する
//!   --size 1366x768 : 窓の大きさを決める(AT-UIX-010 の画面サイズ比べ)
//!   --open <kcd2>   : 文書を開く。--snapshot と組めば絵だけ撮って終わる
//!
//! V1 は画面を出さないと何も確かめられなかったので、
//! 直したかどうかを人が目で見るしかなかった。

#include "V2MainWindow.h"
#include "V2DesktopStartup.h"
#include "V2SelfTest.h"
#include "V2GeometryJob.h"
#include "V2DocumentOpen.h"

#include "kachakacha/base/Version.h"
#include "kachakacha/kernel/KernelInfo.h"

#include <QApplication>
#include <QCoreApplication>
#include <QImage>
#include <QString>
#include <QStringList>

#include <iostream>

namespace {

[[nodiscard]] QString ValueAfter(const QStringList& arguments, const QString& flag)
{
    const int index = arguments.indexOf(flag);
    if (index < 0 || index + 1 >= arguments.size()) {
        return QString();
    }
    return arguments.at(index + 1);
}

//! 窓を実際に描いて画像に落とす。offscreen でも通る。
[[nodiscard]] bool SaveSnapshot(V2MainWindow& window, const QString& path)
{
    window.show();
    QApplication::processEvents();
    // 倍率(QT_SCALE_FACTOR)ぶん大きな絵にする。論理サイズのまま描くと 1 倍と同じ絵になり、
    // 1.25/1.5 倍で字がどう見えるかが分からない(PC 検証 2026-09-19、resp の絵が全部同じだった)。
    const double ratio = window.devicePixelRatioF();
    QImage image(window.size() * ratio, QImage::Format_ARGB32);
    image.setDevicePixelRatio(ratio);
    image.fill(Qt::white);
    window.render(&image);
    return image.save(path);
}

//! 文書を開く。絵も頼まれていれば撮って終わる。
//! 終わってよいときは終了コードを返し、続けてよいときは -1 を返す。
[[nodiscard]] int OpenAndMaybeShoot(V2MainWindow& window, const QString& path,
    const QString& snapshot)
{
    if (!window.OpenDocumentFile(path)) {
        std::cerr << "開けませんでした: " << path.toStdString() << '\n'
                  << window.StatusText().toStdString() << '\n';
        return 5;
    }
    std::cout << "opened " << path.toStdString() << " entities="
              << window.Session().GetDocument().Snapshot().entities.size() << '\n';
    if (!window.RebuildProblems().isEmpty())
        std::cerr << "rebuild diagnostics: " << window.RebuildProblems().toUtf8().constData() << '\n';
    window.Viewport().FitToDocument();
    if (snapshot.isEmpty()) {
        return -1;
    }
    if (!SaveSnapshot(window, snapshot)) {
        std::cerr << "絵を保存できませんでした: " << snapshot.toStdString() << '\n';
        return 3;
    }
    std::cout << "saved " << snapshot.toStdString() << '\n';
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    const auto parsedArguments = DesktopLaunchArguments(argc, argv);
    if (!parsedArguments) return 4;
    const QStringList& arguments = *parsedArguments;

    PrepareDesktopLaunch(arguments);
    if (arguments.contains(QStringLiteral("--version"))) {
        std::cout << kachakacha::v2::base::ProductVersionString() << ' '
                  << kachakacha::v2::base::MigrationNoticeJa() << '\n'
                  << kachakacha::v2::kernel::KernelVersionString() << '\n';
        return 0;
    }

    if(arguments.contains(QStringLiteral("--geometry-job"))) {
        QCoreApplication application(argc,argv);
        return V2GeometryJob::Worker(ValueAfter(arguments,QStringLiteral("--geometry-job")));
    }
#ifdef KACHACAD_NATIVE_VIEWPORT
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
#endif
    QApplication application(argc, argv);
    if(arguments.contains(QStringLiteral("--document-job")))
        return V2DocumentOpen::Worker(ValueAfter(arguments,QStringLiteral("--document-job")));

    const QString state = ValueAfter(arguments, QStringLiteral("--manual-state"));
    const QString snapshot = ValueAfter(arguments, QStringLiteral("--snapshot"));

    if (arguments.contains(QStringLiteral("--self-test")) || arguments.contains(QStringLiteral("--self-test-list"))) {
        return kachakacha::v2::selftest::RunSelfTest();
    }

    // AT-UIX-010。画面の大きさを外から決められるようにする。
    // 1366x768 と 1920x1080 の両方で、同じ状態の絵を撮って見比べる。
    const QString sizeText = ValueAfter(arguments, QStringLiteral("--size"));
    int windowWidth = 1180;
    int windowHeight = 760;
    if (!sizeText.isEmpty()) {
        const QStringList parts = sizeText.split(QStringLiteral("x"));
        if (parts.size() != 2) {
            std::cerr << "--size は 1366x768 の形で渡してください\n";
            return 4;
        }
        windowWidth = parts.at(0).toInt();
        windowHeight = parts.at(1).toInt();
        if (windowWidth < 640 || windowHeight < 400) {
            std::cerr << "--size が小さすぎます\n";
            return 4;
        }
    }

    V2MainWindow window;
    const QString openPath = ValueAfter(arguments, QStringLiteral("--open"));
    if (!openPath.isEmpty() && snapshot.isEmpty() && state.isEmpty()) {
        StartDesktopDocument(window, openPath, windowWidth, windowHeight);
        return QApplication::exec();
    }
    if (!openPath.isEmpty()) {
        const int code = OpenAndMaybeShoot(window, openPath, snapshot);
        if (code >= 0) {
            return code;
        }
    }
    if (!state.isEmpty()) {
        window.resize(windowWidth, windowHeight);
        if (state.startsWith(QStringLiteral("ui-"))) {
            // 正本と見比べる場面は、**見えている画面のまま作る**(§20)。
            // 隠したまま作ると、見えていないカードは押せず(押させない作りにした)、
            // 棚の前後もその場では決まらない。撮ってから「実は後ろだった」では
            // 見比べる意味がない。
            window.show();
            QApplication::processEvents();
        }
        if (!window.ApplyManualState(state)) {
            std::cerr << "知らない状態です: " << state.toStdString() << '\n';
            return 2;
        }
        if (!snapshot.isEmpty()) {
            if (!SaveSnapshot(window, snapshot)) {
                std::cerr << "絵を保存できませんでした: " << snapshot.toStdString()
                          << '\n';
                return 3;
            }
            std::cout << "saved " << snapshot.toStdString() << '\n';
            return 0;
        }
    }

    window.resize(windowWidth, windowHeight);
    window.show();
    ObserveDesktopStartup(window);
    return QApplication::exec();
}
