#pragma once

// SCRIPT fragment of the onboarding panel (concatenated into kOnboardingJs, shares its scope):
// the opening and every card of the tour. The route that strings them together and the endings are
// in OnboardingRoutesJs.h. A card carries:
//
//   title, body, expr   what Clappy says, and his face ('curious', 'happy', 'focused', 'love')
//   target              what to spotlight and point at while it is on screen: a panel id,
//                       'Parent>Child' (an id inside another), or a list (the first one found is
//                       lit). Nothing is required of the user: the card only points, and Next
//                       moves on.
//
// The tour is meant to be read in a minute and skipped at any time, so keep each card to a couple
// of short sentences. Every one has to be true of the real UI: labels and keys were checked against
// the panels they name (Docs/ui/native-ui.md, Docs/features/bot-takes.md). The editor, Config and
// Render are the native UI, which Panorama cannot spotlight.
//
// Plain ASCII on purpose. Non-ASCII punctuation is written as a JS \u escape.

R"OBJS(
    var OPENING = { title: T("Hi, I'm Clappy."), expr: 'happy',
      body: T("I'm the clapper for SOURCE:MVM. Want a one-minute look around?") };
    var CHOICES = [{ label: T('Show me around'), route: 'tour' }];

    var TOUR_STEPS = [
      { title: T('Your demos'), expr: 'curious', target: ['FmOrgAddBtn', 'MainMenuNavBarWatch'],
        body: T('The gold film button on the main menu opens Movie Making, where your demos live. The + adds files or whole folders.') },
      { title: T('Press Watch'), expr: 'happy', target: ['FmDownloadedBody>id-mi-watch', 'MainMenuNavBarWatch'],
        body: T('Pick a demo and press Watch. If a CS2 update broke it, a copy gets repaired. Your file stays as it is.') },
      { title: T('Open the editor'), expr: 'focused', target: 'MirvOpenEditor',
        body: T('In a demo, press Open editor on the bar at the bottom. Exit, at the top of the editor, brings the bar back.') },
      { title: T('Three workspaces'), expr: 'curious',
        body: T('Camera makes the moves. Config changes the look, the effects and the bots. Render saves the video.') },
      { title: T('Your first shot'), expr: 'happy',
        body: T('Press {0} to drop a camera key, move on in the demo and drop another. {1} plays the path.', K('marker.place', 'K'), K('path.play', 'J')) },
      { title: T('Find any setting'), expr: 'focused',
        body: T('Press Ctrl+K and type what you want. Need more room? Drag the edge of a panel. Double-click puts it back.') },
      { title: T('Direct bots'), expr: 'curious',
        body: T('In a private match, press Insert for the menu, then open Config > Bots. Record your moves and a bot plays them back.') }
    ];
)OBJS"
