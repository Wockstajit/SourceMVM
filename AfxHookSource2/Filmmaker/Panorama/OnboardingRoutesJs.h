#pragma once

// ROUTES fragment of the onboarding panel (concatenated into kOnboardingJs after
// OnboardingScriptJs.h, shares its scope): the tour as a route, its ending and the goodbye. Route names match
// Onboarding.cpp's kRoutes.
//
// Plain ASCII on purpose. Non-ASCII punctuation is written as a JS \u escape.

R"OBJS(
    var ROUTES = { tour: { name: T('Quick tour'), steps: TOUR_STEPS } };

    var FINALE = { title: T("That's a wrap!"), expr: 'love', action: T('Done'),
      body: T('Go make something. Type mvm_onboarding in the console to see this again.') };
    // What he says on his way out: after the last card, or when the tour is skipped.
    var BYE_DONE = { title: T('See you on set!'), expr: 'happy', body: '' };
    var BYE_SKIPPED = { title: T('See you on set!'), expr: 'happy',
      body: T('Type mvm_onboarding in the console to bring me back.') };
    // Poke him three times quickly and he swoons. Shown for a moment, then the card returns.
    var SWOON = { title: T('Easy, director.'), expr: 'love',
      body: T("Poke me like that again and I'll fall for you. Oh no. Too late.") };
)OBJS"
