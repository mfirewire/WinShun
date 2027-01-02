// 空格预览's keys (core/SpacePreview.h, GitHub #637): which of those typed over
// the files of Explorer are the preview's, and which must reach Explorer.

#include "SpacePreview.h"

#include <QtTest>

using namespace ws::spacepreview;

namespace {

Context onFiles()
{
    Context c;
    c.files = true;
    return c;
}

Context upOverFiles()
{
    Context c = onFiles();
    c.showing = true;
    return c;
}

constexpr Decision kPass {};
constexpr Decision kShow {Act::Show, true};
constexpr Decision kClose {Act::Close, true};
constexpr Decision kSwallow {Act::None, true};
constexpr Decision kFollow {Act::Follow, false};

} // namespace

class SpacePreviewTest : public QObject {
    Q_OBJECT

private slots:
    void spaceShowsAndCloses()
    {
        Keys keys;
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 1000), kShow);
        QCOMPARE(keys.lastIgnore(), IgnoreReason::None);
        QCOMPARE(keys.key(kVkSpace, true, upOverFiles(), 1500), kSwallow); // held: once for one press
        QCOMPARE(keys.lastIgnore(), IgnoreReason::AlreadyTaken);
        QCOMPARE(keys.key(kVkSpace, false, upOverFiles(), 1080), kSwallow); // a tap: stays up
        QCOMPARE(keys.key(kVkSpace, true, upOverFiles(), 3000), kClose);
        QCOMPARE(keys.key(kVkSpace, false, Context {}, 3050), kSwallow); // its release goes with it
        QCOMPARE(keys.key(kVkSpace, false, Context {}, 3060), kPass); // one with no press taken does not
    }

    void heldToLookClosesWhenLetGo()
    {
        Keys keys;
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 1000), kShow);
        QCOMPARE(keys.key(kVkSpace, false, upOverFiles(), 1000 + kPeekMs), kClose);
        // The press that closes it does nothing more when held.
        QCOMPARE(keys.key(kVkSpace, true, upOverFiles(), 5000), kClose);
        QCOMPARE(keys.key(kVkSpace, false, Context {}, 6000), kSwallow);
    }

    // Let go while another window had the keys (the hook never saw it): the
    // next press is a press, not a repeat of that one.
    void aReleaseThatWasNeverSeen()
    {
        Keys keys;
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 1000), kShow);
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 5000), kShow);
        // A key really held repeats, the first time after a second at most.
        QCOMPARE(keys.key(kVkSpace, true, upOverFiles(), 6000), kSwallow);
        QCOMPARE(keys.key(kVkSpace, true, upOverFiles(), 6033), kSwallow);
        QCOMPARE(keys.key(kVkSpace, true, upOverFiles(), 6066), kSwallow);
    }

    void anotherKeyCannotRenewALostRelease()
    {
        Keys keys;
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 1000), kShow);
        keys.frontChanged(); // Space came up while the hook was away.
        QCOMPARE(keys.key(kVkEscape, true, upOverFiles(), 4000), kClose);
        QCOMPARE(keys.key(kVkEscape, false, onFiles(), 4050), kSwallow);
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 4200), kShow);

        // An unseen Esc release likewise cannot make Esc inert in a new preview.
        QCOMPARE(keys.key(kVkSpace, false, upOverFiles(), 4250), kSwallow);
        QCOMPARE(keys.key(kVkEscape, true, upOverFiles(), 4400), kClose);
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 7000), kShow);
        QCOMPARE(keys.key(kVkEscape, true, upOverFiles(), 7100), kClose);
    }

    void aSpaceAnywhereElse()
    {
        Keys keys;
        QCOMPARE(keys.key(kVkSpace, true, Context {}, 1000), kPass); // a name being renamed, the address bar
        QCOMPARE(keys.lastIgnore(), IgnoreReason::NotFiles);
        for (const auto& [set, expected] : std::initializer_list<std::pair<bool Context::*, IgnoreReason>> {
                 {&Context::ctrl, IgnoreReason::Modifiers},
                 {&Context::shift, IgnoreReason::Modifiers},
                 {&Context::altOrWin, IgnoreReason::Modifiers},
                 {&Context::dragging, IgnoreReason::Dragging},
                 {&Context::others, IgnoreReason::OthersRunning},
             }) {
            Context c = onFiles();
            c.*set = true;
            QCOMPARE(keys.key(kVkSpace, true, c, 2000), kPass);
            QCOMPARE(keys.lastIgnore(), expected);
            QCOMPARE(keys.key(kVkSpace, false, c, 2010), kPass);
        }
        // QuickLook started while ours is up: Space still closes ours.
        Context c = upOverFiles();
        c.others = true;
        QCOMPARE(keys.key(kVkSpace, true, c, 3000), kClose);
        QCOMPARE(keys.lastIgnore(), IgnoreReason::None);
    }

    void aSpaceInANameBeingTyped()
    {
        Keys keys;
        QCOMPARE(keys.key('M', true, onFiles(), 1000), kPass);
        QCOMPARE(keys.key('Y', true, onFiles(), 1200), kPass);
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 1600), kPass); // "my "
        QCOMPARE(keys.lastIgnore(), IgnoreReason::TypingCooldown);
        QCOMPARE(keys.key(kVkSpace, false, onFiles(), 1650), kPass);
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 2500), kPass); // the space went on with the name
        QCOMPARE(keys.lastIgnore(), IgnoreReason::TypingCooldown);
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 2500 + kTypingMs), kShow); // a pause: done typing
        QCOMPARE(keys.lastIgnore(), IgnoreReason::None);
    }

    void movingOnEndsTheName()
    {
        for (const unsigned vk : {0x28u /* Down */, kVkReturn, kVkEscape, kVkBack}) {
            Keys keys;
            QCOMPARE(keys.key('A', true, onFiles(), 1000), kPass);
            keys.key(vk, true, onFiles(), 1100);
            QCOMPARE(keys.key(kVkSpace, true, onFiles(), 1200), kShow);
        }
        Keys keys;
        keys.key('A', true, onFiles(), 1000);
        keys.frontChanged(); // over to another window and back
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 1200), kShow);
    }

    void shortcutsAreNotTyping()
    {
        Keys keys;
        Context c = onFiles();
        c.ctrl = true;
        QCOMPARE(keys.key('A', true, c, 1000), kPass); // Ctrl+A, then Space
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 1100), kShow);
    }

    void whileItIsUp()
    {
        Keys keys;
        for (unsigned vk = kVkPrior; vk <= kVkDown; ++vk) // Page Up/Down, End, Home, the arrows
            QCOMPARE(keys.key(vk, true, upOverFiles(), 1000), kFollow);
        QCOMPARE(keys.key('B', true, upOverFiles(), 1000), kFollow); // jumping to a name
        QCOMPARE(keys.key(kVkReturn, true, upOverFiles(), 3000), (Decision {Act::Close, false})); // Explorer opens it
        QCOMPARE(keys.key(kVkDelete, true, upOverFiles(), 3000), kFollow);
        QCOMPARE(keys.key(kVkF2, true, upOverFiles(), 3000), kPass);
        QCOMPARE(keys.key(kVkEscape, true, upOverFiles(), 3000), kClose);
        QCOMPARE(keys.key(kVkEscape, false, Context {}, 3050), kSwallow);
    }

    void nothingIsTakenWhileItIsNotUp()
    {
        Keys keys;
        for (const unsigned vk : {kVkEscape, kVkReturn, kVkDelete, kVkF2, kVkBack, 0x26u /* Up */, 0x28u /* Down */})
            QCOMPARE(keys.key(vk, true, onFiles(), 1000), kPass);
    }

    void aRenameBoxKeepsItsKeys()
    {
        Keys keys;
        Context c; // the preview up, the focus in a name being renamed
        c.showing = true;
        for (const unsigned vk : {kVkSpace, kVkEscape, kVkReturn, kVkDelete})
            QCOMPARE(keys.key(vk, true, c, 1000), kPass);
    }

    void copiesTheTextPickedAndOtherwiseTheFile()
    {
        Keys keys;
        Context c = upOverFiles();
        c.ctrl = true;
        QCOMPARE(keys.key('C', true, c, 1000), kPass); // Explorer copies the file
        c.textPicked = true;
        QCOMPARE(keys.key('C', true, c, 2000), (Decision {Act::Copy, true}));
        QCOMPARE(keys.key('C', false, c, 2050), kSwallow);
    }

    // Ctrl+A over a text preview is the preview's (GitHub #755): all of
    // its text, not Explorer's files; then Ctrl+C copies that pick.
    void selectAllTheTextShown()
    {
        Keys keys;
        Context c = upOverFiles();
        c.ctrl = true;
        QCOMPARE(keys.key('A', true, c, 1000), kPass); // no text to take: Explorer's
        c.hasText = true;
        QCOMPARE(keys.key('A', true, c, 2000), (Decision {Act::SelectAll, true}));
        QCOMPARE(keys.key('A', true, c, 2033), kSwallow); // held: once for one press
        QCOMPARE(keys.key('A', false, c, 2100), kSwallow); // its release goes with it
        c.textPicked = true; // all of it picked now
        QCOMPARE(keys.key('C', true, c, 3000), (Decision {Act::Copy, true}));
        QCOMPARE(keys.key('C', false, c, 3050), kSwallow);
        // Shift or Alt (Caps Lock held counts there) with it: Explorer's.
        Context shifted = c;
        shifted.shift = true;
        QCOMPARE(keys.key('A', true, shifted, 4000), kPass);
        Context alted = c;
        alted.altOrWin = true;
        QCOMPARE(keys.key('A', true, alted, 5000), kPass);
        // Not up: Explorer's, text or none.
        Context down = onFiles();
        down.ctrl = true;
        down.hasText = true;
        QCOMPARE(keys.key('A', true, down, 6000), kPass);
        // Not on the files: the rename box keeps it.
        Context elsewhere;
        elsewhere.showing = true;
        elsewhere.ctrl = true;
        elsewhere.hasText = true;
        QCOMPARE(keys.key('A', true, elsewhere, 7000), kPass);
    }

    void letsGoOfAFileItHoldsBeforeDeleteOrRename()
    {
        Keys keys;
        Context c = upOverFiles();
        c.holdsFile = true;
        QCOMPARE(keys.key(kVkDelete, true, c, 1000), (Decision {Act::Release, true}));
        QCOMPARE(keys.key(kVkDelete, false, c, 1050), kSwallow);
        QCOMPARE(keys.key(kVkF2, true, c, 2000), (Decision {Act::Release, true}));
    }

    void theClockWrapping()
    {
        Keys keys;
        keys.key('A', true, onFiles(), 0xFFFFFF00u);
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 0x00000010u), kPass); // 272 ms later
        QCOMPARE(keys.key(kVkSpace, true, onFiles(), 0x00001000u), kShow);
    }

    void looksOnlyAtItsKeys()
    {
        QVERIFY(concerns(kVkSpace));
        QVERIFY(concerns('C'));
        QVERIFY(concerns(kVkF2));
        QVERIFY(!concerns(0x70)); // F1
        QVERIFY(!concerns(0x10)); // Shift
        QVERIFY(!concerns(0x09)); // Tab
    }
};

QTEST_GUILESS_MAIN(SpacePreviewTest)
#include "tst_spacepreview.moc"
