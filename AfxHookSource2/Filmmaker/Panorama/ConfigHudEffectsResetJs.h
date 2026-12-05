#pragma once
// Whole Effects tab: Particle packs, Smoke & Tint, World effects and Event FX. Sun & exposure and
// Skybox & clouds moved to LOOK (UI audit C1), and LOOK's footer resets them (`effects reset look`).
R"CFJS(
    var fxFooter=footerCard(pageEffects);
    var fxKeep=keepToggle(fxFooter,'effects','fxKeep',T('Look and Effects settings'));
    var fxReset=resetFooter(fxFooter,function(){return {label:T('EFFECTS'),
      cmds:['mirv_filmmaker effects reset effects','mirv_filmmaker worldwarp reset','mirv_filmmaker eventfx reset'],
      local:function(){
        for(var key in fxResetLocal) if(key==='atmosphere'&&fxResetLocal[key]) fxResetLocal[key]();
      }
    };},'effects');
    renderHooks.push(function(st){fxReset.paint();fxKeep.sync(st);});
)CFJS"
