(function () {
  "use strict";
  if (window.__aswainMobileLoaded) return;
  window.__aswainMobileLoaded = true;

  function $(id) {
    return document.getElementById(id);
  }

  function ready(fn) {
    if (document.readyState === "loading") {
      document.addEventListener("DOMContentLoaded", fn, { once: true });
    } else {
      fn();
    }
  }

  ready(function () {
    document.body.classList.add("aswain-mobile");

    // Always use the full drawer menu on mobile, never the collapsed desktop rail.
    try {
      localStorage.setItem("soundline_sidebar_collapsed", "0");
    } catch (_) {}
    var shell = $("appShell");
    if (shell) shell.classList.remove("sidebar-collapsed");

    // Backdrops live inside the app-shell stacking context so the drawer/sheet paint above them.
    var backdropHost = shell || document.body;
    var navBackdrop = document.createElement("div");
    navBackdrop.className = "aswain-nav-backdrop";
    navBackdrop.id = "aswainNavBackdrop";
    backdropHost.appendChild(navBackdrop);

    // Backdrop for the queue sheet (kept beside the sheet so it shares its stacking context).
    var queueBackdrop = document.createElement("div");
    queueBackdrop.className = "aswain-queue-backdrop";
    queueBackdrop.id = "aswainQueueBackdrop";
    var queueHost = document.querySelector(".content-area") || backdropHost;
    queueHost.appendChild(queueBackdrop);

    // Hamburger button in the top bar.
    var topbarLeft = document.querySelector(".topbar-left");
    if (topbarLeft) {
      var menuBtn = document.createElement("button");
      menuBtn.type = "button";
      menuBtn.id = "aswainMenuBtn";
      menuBtn.className = "icon-btn aswain-menu-btn";
      menuBtn.setAttribute("aria-label", "Menu");
      menuBtn.innerHTML =
        '<svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round"><line x1="3" y1="6" x2="21" y2="6"/><line x1="3" y1="12" x2="21" y2="12"/><line x1="3" y1="18" x2="21" y2="18"/></svg>';
      topbarLeft.insertBefore(menuBtn, topbarLeft.firstChild);
      menuBtn.addEventListener("click", function (e) {
        e.preventDefault();
        e.stopPropagation();
        toggleNav();
      });
    }

    function isNavOpen() {
      return document.body.classList.contains("aswain-nav-open");
    }

    function openNav() {
      document.body.classList.add("aswain-nav-open");
    }

    function closeNav() {
      document.body.classList.remove("aswain-nav-open");
    }

    function toggleNav() {
      if (isNavOpen()) closeNav();
      else openNav();
    }

    navBackdrop.addEventListener("click", closeNav);

    // The desktop collapse button opens the mobile drawer instead of collapsing.
    window.addEventListener(
      "click",
      function (e) {
        var t = e.target;
        var btn = t && t.closest ? t.closest("#btnToggleSidebar") : null;
        if (!btn) return;
        e.preventDefault();
        e.stopPropagation();
        toggleNav();
      },
      true
    );

    // Close the drawer after choosing a destination.
    var sidebar = $("appSidebar");
    if (sidebar) {
      sidebar.addEventListener("click", function (e) {
        var t = e.target;
        if (t && t.closest && t.closest(".nav-item, .dock-auth-btn, .dock-token-btn")) {
          closeNav();
        }
      });
    }

    // Queue drawer: mirror its .collapsed state onto <body> for the backdrop.
    var queueDrawer = $("queueDrawer");
    if (queueDrawer) {
      var syncQueueBackdrop = function () {
        var open = !queueDrawer.classList.contains("collapsed");
        document.body.classList.toggle("aswain-queue-open", open);
      };
      if (window.MutationObserver) {
        new MutationObserver(syncQueueBackdrop).observe(queueDrawer, {
          attributes: true,
          attributeFilter: ["class"],
        });
      }
      syncQueueBackdrop();
      queueBackdrop.addEventListener("click", function () {
        var closeBtn = $("btnCloseQueue");
        if (closeBtn) closeBtn.click();
      });
    }

    // Backdrop for the DSP popover: a tap on empty space/dimmed area only closes the panel
    // instead of falling through to a track row underneath and starting playback.
    var dspBackdrop = document.createElement("div");
    dspBackdrop.className = "aswain-dsp-backdrop";
    dspBackdrop.id = "aswainDspBackdrop";
    document.body.appendChild(dspBackdrop);
    var dspPopoverEl = $("dspPopover");
    var syncDspBackdrop = function () {
      var open = Boolean(dspPopoverEl && !dspPopoverEl.classList.contains("hidden"));
      document.body.classList.toggle("aswain-dsp-open", open);
    };
    if (dspPopoverEl && window.MutationObserver) {
      new MutationObserver(syncDspBackdrop).observe(dspPopoverEl, {
        attributes: true,
        attributeFilter: ["class"],
      });
    }
    syncDspBackdrop();
    var closeDsp = function () {
      if (!dspPopoverEl || dspPopoverEl.classList.contains("hidden")) return false;
      var dspBtn = $("btnDsp");
      if (dspBtn) dspBtn.click();
      else dspPopoverEl.classList.add("hidden");
      syncDspBackdrop();
      return true;
    };
    dspBackdrop.addEventListener("click", function (e) {
      e.preventDefault();
      e.stopPropagation();
      closeDsp();
    });
    // Swallow the touch sequence too so the synthetic click can never reach the content below.
    dspBackdrop.addEventListener("touchend", function (e) {
      e.preventDefault();
      e.stopPropagation();
      closeDsp();
    }, { passive: false });

    // ------------------------------------------------------------------
    // Shared gesture helpers
    // ------------------------------------------------------------------

    var clickGuardUntil = 0;
    function armClickGuard(ms) {
      clickGuardUntil = Date.now() + (ms || 420);
    }
    // Registered early in capture phase so a swipe never turns into a tap on whatever was underneath.
    document.addEventListener("click", function (e) {
      if (clickGuardUntil && Date.now() <= clickGuardUntil) {
        clickGuardUntil = 0;
        e.preventDefault();
        e.stopImmediatePropagation();
      }
    }, true);
    // A fresh touch is a deliberate tap: do not swallow it just because it followed a swipe quickly.
    document.addEventListener("touchstart", function () {
      clickGuardUntil = 0;
    }, true);

    // Chromium disables compositor-threaded scrolling on any document with a non-passive
    // touchmove listener. Keep the persistent document listeners passive and only attach a
    // non-passive blocker while a horizontal/swipe drag is actually committed.
    var touchMoveBlocker = null;
    function syncTouchBlock() {
      var need = Boolean(
        (navDrag && navDrag.committed) ||
        (queueDrag && queueDrag.committed) ||
        (panelDrag && panelDrag.committed) ||
        (nowPull && nowPull.committed)
      );
      if (need && !touchMoveBlocker) {
        touchMoveBlocker = function (e) {
          if (e.cancelable) e.preventDefault();
        };
        document.addEventListener("touchmove", touchMoveBlocker, { passive: false });
      } else if (!need && touchMoveBlocker) {
        document.removeEventListener("touchmove", touchMoveBlocker, { passive: false });
        touchMoveBlocker = null;
      }
    }

    function isQueueOpen() {
      var qd = $("queueDrawer");
      return Boolean(qd && !qd.classList.contains("collapsed"));
    }

    function isDspOpen() {
      return Boolean(dspPopoverEl && !dspPopoverEl.classList.contains("hidden"));
    }

    function closeQueue() {
      var closeBtn = $("btnCloseQueue");
      if (closeBtn) closeBtn.click();
    }

    function hasOpenModal() {
      return Boolean(document.querySelector(".modal-backdrop:not(.hidden)"));
    }

    // ------------------------------------------------------------------
    // Navigation drawer: live drag to close; free swipe from content is below
    // ------------------------------------------------------------------

    var navEl = $("appSidebar");
    var navDrag = null;

    function navWidth() {
      if (!navEl) return 302;
      return navEl.getBoundingClientRect().width || navEl.offsetWidth || 302;
    }

    function paintNavDrag(offset) {
      if (!navEl) return;
      var w = navWidth();
      var clamped = Math.max(-w, Math.min(0, offset));
      var progress = Math.max(0, Math.min(1, 1 - Math.abs(clamped) / w));
      navEl.style.transition = "none";
      navEl.style.visibility = "visible";
      navEl.style.transform = "translate3d(" + clamped + "px, 0, 0)";
      navBackdrop.style.transition = "none";
      navBackdrop.style.opacity = String(progress);
      navBackdrop.style.pointerEvents = progress > 0.02 ? "auto" : "none";
    }

    function clearNavDrag() {
      if (navEl) {
        navEl.style.transition = "";
        navEl.style.visibility = "";
        navEl.style.transform = "";
      }
      navBackdrop.style.transition = "";
      navBackdrop.style.opacity = "";
      navBackdrop.style.pointerEvents = "";
    }

    function settleNavDrag(open) {
      document.body.classList.toggle("aswain-nav-open", open);
      clearNavDrag();
    }

    document.addEventListener("touchstart", function (e) {
      if (e.touches.length !== 1) {
        navDrag = null;
        return;
      }
      if (!isNavOpen()) return;
      var t = e.touches[0];
      var target = e.target;
      if (navEl && navEl.contains(target) && !(target.closest && target.closest(".account-popover"))) {
        navDrag = { mode: "close", startX: t.clientX, startY: t.clientY, startTime: Date.now(), committed: false };
      }
    }, { passive: true });

    document.addEventListener("touchmove", function (e) {
      if (!navDrag) return;
      if (e.touches.length !== 1) {
        navDrag = null;
        clearNavDrag();
        return;
      }
      var t = e.touches[0];
      var dx = t.clientX - navDrag.startX;
      var dy = t.clientY - navDrag.startY;
      if (!navDrag.committed) {
        if (Math.abs(dx) < 8 && Math.abs(dy) < 8) return;
        if (Math.abs(dy) > Math.abs(dx) * 1.15) {
          navDrag = null;
          return;
        }
        if (navDrag.mode === "open" && dx <= 0) {
          navDrag = null;
          return;
        }
        if (navDrag.mode === "close" && dx >= 0) {
          navDrag = null;
          return;
        }
        navDrag.committed = true;
        syncTouchBlock();
      }
      var w = navWidth();
      paintNavDrag(navDrag.mode === "open" ? -w + Math.max(0, dx) : Math.min(0, dx));
    }, { passive: true });

    function finishNavDrag(e, cancelled) {
      if (!navDrag) return;
      var d = navDrag;
      navDrag = null;
      syncTouchBlock();
      if (!d.committed) return;
      if (cancelled) {
        settleNavDrag(d.mode === "close");
        return;
      }
      var t = e.changedTouches && e.changedTouches[0];
      var dx = t ? t.clientX - d.startX : 0;
      var elapsed = Math.max(1, Date.now() - d.startTime);
      var velocity = Math.abs(dx) / elapsed;
      var w = navWidth();
      var open;
      if (d.mode === "open") {
        open = dx > w * 0.28 || (dx > 24 && velocity > 0.35);
      } else {
        open = !(dx < -w * 0.22 || (dx < -24 && velocity > 0.35));
      }
      settleNavDrag(open);
      armClickGuard(420);
    }

    document.addEventListener("touchend", function (e) {
      finishNavDrag(e, false);
    }, { passive: true });
    document.addEventListener("touchcancel", function (e) {
      finishNavDrag(e, true);
    }, { passive: true });

    // ------------------------------------------------------------------
    // Queue sheet: live swipe-right to close
    // ------------------------------------------------------------------

    var queueEl = $("queueDrawer");
    var queueDrag = null;

    function queueWidth() {
      if (!queueEl) return 360;
      return queueEl.getBoundingClientRect().width || queueEl.offsetWidth || 360;
    }

    function paintQueueDrag(offset) {
      if (!queueEl) return;
      var w = queueWidth();
      var clamped = Math.max(0, Math.min(w, offset));
      queueEl.style.transition = "none";
      queueEl.style.transform = "translate3d(" + clamped + "px, 0, 0)";
      queueBackdrop.style.transition = "none";
      queueBackdrop.style.opacity = String(Math.max(0, 1 - clamped / w));
      queueBackdrop.style.pointerEvents = "auto";
    }

    function clearQueueDrag() {
      if (queueEl) {
        queueEl.style.transition = "";
        queueEl.style.transform = "";
      }
      queueBackdrop.style.transition = "";
      queueBackdrop.style.opacity = "";
      queueBackdrop.style.pointerEvents = "";
    }

    document.addEventListener("touchstart", function (e) {
      if (e.touches.length !== 1 || !isQueueOpen() || !queueEl) {
        queueDrag = null;
        return;
      }
      if (!queueEl.contains(e.target)) return;
      var t = e.touches[0];
      queueDrag = { startX: t.clientX, startY: t.clientY, startTime: Date.now(), committed: false };
    }, { passive: true });

    document.addEventListener("touchmove", function (e) {
      if (!queueDrag) return;
      if (e.touches.length !== 1) {
        queueDrag = null;
        clearQueueDrag();
        return;
      }
      var t = e.touches[0];
      var dx = t.clientX - queueDrag.startX;
      var dy = t.clientY - queueDrag.startY;
      if (!queueDrag.committed) {
        if (Math.abs(dx) < 8 && Math.abs(dy) < 8) return;
        if (dx <= 0 || Math.abs(dy) > Math.abs(dx) * 1.15) {
          queueDrag = null;
          return;
        }
        queueDrag.committed = true;
        syncTouchBlock();
      }
      paintQueueDrag(Math.max(0, dx));
    }, { passive: true });

    function finishQueueDrag(e, cancelled) {
      if (!queueDrag) return;
      var d = queueDrag;
      queueDrag = null;
      syncTouchBlock();
      if (!d.committed) return;
      if (cancelled) {
        clearQueueDrag();
        return;
      }
      var t = e.changedTouches && e.changedTouches[0];
      var dx = t ? t.clientX - d.startX : 0;
      var elapsed = Math.max(1, Date.now() - d.startTime);
      var velocity = dx / elapsed;
      var w = queueWidth();
      var shouldClose = dx > w * 0.24 || (dx > 28 && velocity > 0.35);
      if (shouldClose) {
        closeQueue();
      }
      clearQueueDrag();
      armClickGuard(420);
    }

    document.addEventListener("touchend", function (e) {
      finishQueueDrag(e, false);
    }, { passive: true });
    document.addEventListener("touchcancel", function (e) {
      finishQueueDrag(e, true);
    }, { passive: true });

    // ------------------------------------------------------------------
    // Free panel swipes: swipe right anywhere on the content to open the
    // navigation drawer, swipe left to open the queue / playlist sheet.
    // Vertical drags and horizontal scrollers are left untouched.
    // ------------------------------------------------------------------

    var panelDrag = null;

    function canStartPanelSwipe(target) {
      if (!target || !target.closest) return false;
      if (!target.closest("#mainView")) return false;
      if (target.closest("input, textarea, select, [contenteditable='true']")) return false;
      var el = target;
      while (el && el !== document.body) {
        if (el.scrollWidth > el.clientWidth + 4) {
          var ox = window.getComputedStyle(el).overflowX;
          if (ox === "auto" || ox === "scroll") return false;
        }
        el = el.parentElement;
      }
      return true;
    }

    document.addEventListener("touchstart", function (e) {
      if (e.touches.length !== 1) {
        panelDrag = null;
        return;
      }
      panelDrag = null;
      if (isNavOpen() || isQueueOpen() || isDspOpen() || hasOpenModal()) return;
      if (!canStartPanelSwipe(e.target)) return;
      var t = e.touches[0];
      panelDrag = {
        startX: t.clientX,
        startY: t.clientY,
        startTime: Date.now(),
        committed: false,
        mode: "",
      };
    }, { passive: true });

    document.addEventListener("touchmove", function (e) {
      if (!panelDrag) return;
      if (e.touches.length !== 1) {
        panelDrag = null;
        return;
      }
      var t = e.touches[0];
      var dx = t.clientX - panelDrag.startX;
      var dy = t.clientY - panelDrag.startY;
      if (!panelDrag.committed) {
        if (Math.abs(dx) < 10 && Math.abs(dy) < 10) return;
        if (Math.abs(dy) > Math.abs(dx) * 1.15) {
          panelDrag = null;
          return;
        }
        if (Math.abs(dx) < 10) return;
        panelDrag.mode = dx > 0 ? "nav" : "queue";
        panelDrag.committed = true;
        syncTouchBlock();
      }
      if (panelDrag.mode === "nav") {
        var w = navWidth();
        paintNavDrag(Math.max(-w, Math.min(0, -w + dx)));
      } else {
        var qw = queueWidth();
        paintQueueDrag(Math.max(0, Math.min(qw, qw + dx)));
      }
    }, { passive: true });

    function finishPanelDrag(e, cancelled) {
      if (!panelDrag) return;
      var d = panelDrag;
      panelDrag = null;
      syncTouchBlock();
      if (!d.committed) return;
      if (cancelled) {
        if (d.mode === "nav") settleNavDrag(false);
        else clearQueueDrag();
        return;
      }
      var t = e.changedTouches && e.changedTouches[0];
      var dx = t ? t.clientX - d.startX : 0;
      var elapsed = Math.max(1, Date.now() - d.startTime);
      var velocity = Math.abs(dx) / elapsed;
      if (d.mode === "nav") {
        var w = navWidth();
        var open = dx > w * 0.28 || (dx > 24 && velocity > 0.35);
        settleNavDrag(open);
      } else {
        var qw = queueWidth();
        var dist = -dx;
        var openQ = dist > qw * 0.28 || (dist > 24 && velocity > 0.35);
        clearQueueDrag();
        if (openQ && !isQueueOpen()) {
          // mainView's touchend handler may already have armed the click guard before this
          // document-level handler runs; let our own programmatic click through and re-arm below.
          clickGuardUntil = 0;
          var toggleQueue = $("btnToggleQueue");
          if (toggleQueue) toggleQueue.click();
        }
      }
      armClickGuard(420);
    }

    document.addEventListener("touchend", function (e) {
      finishPanelDrag(e, false);
    }, { passive: true });
    document.addEventListener("touchcancel", function (e) {
      finishPanelDrag(e, true);
    }, { passive: true });

    // ------------------------------------------------------------------
    // Player bar: swipe left/right = previous/next, swipe up = open Now Playing
    // ------------------------------------------------------------------

    var playerBarEl = $("playerBar");
    var playerTrackEl = playerBarEl ? playerBarEl.querySelector(".player-track") : null;
    var playerDrag = null;
    var playerResetTimer = 0;

    function resetPlayerDragVisual(animate) {
      if (!playerTrackEl) return;
      clearTimeout(playerResetTimer);
      if (animate) {
        playerTrackEl.style.transition = "transform 180ms cubic-bezier(0.2, 0.8, 0.2, 1), opacity 180ms ease";
      } else {
        playerTrackEl.style.transition = "";
      }
      playerTrackEl.style.transform = "";
      playerTrackEl.style.opacity = "";
      if (animate) {
        playerResetTimer = setTimeout(function () {
          if (playerTrackEl) playerTrackEl.style.transition = "";
        }, 200);
      }
    }

    if (playerBarEl && playerTrackEl) {
      playerBarEl.addEventListener("touchstart", function (e) {
        if (e.touches.length !== 1 || playerBarEl.classList.contains("is-idle")) {
          playerDrag = null;
          return;
        }
        var target = e.target;
        if (target.closest && target.closest(".transport-controls, .waveform-row, .player-right, .dsp-popover")) {
          playerDrag = null;
          return;
        }
        if (isNavOpen() || isQueueOpen() || isDspOpen() || hasOpenModal()) {
          playerDrag = null;
          return;
        }
        var t = e.touches[0];
        clearTimeout(playerResetTimer);
        playerTrackEl.style.transition = "none";
        playerDrag = {
          startX: t.clientX,
          startY: t.clientY,
          startTime: Date.now(),
          axis: "",
          dx: 0,
          dy: 0,
        };
      }, { passive: true });

      playerBarEl.addEventListener("touchmove", function (e) {
        if (!playerDrag) return;
        if (e.touches.length !== 1) {
          playerDrag = null;
          resetPlayerDragVisual(true);
          return;
        }
        var t = e.touches[0];
        var dx = t.clientX - playerDrag.startX;
        var dy = t.clientY - playerDrag.startY;
        if (!playerDrag.axis) {
          if (Math.abs(dx) < 10 && Math.abs(dy) < 10) return;
          if (Math.abs(dx) >= Math.abs(dy) * 1.15) {
            playerDrag.axis = "x";
          } else if (dy < 0 && Math.abs(dy) > Math.abs(dx) * 1.15) {
            playerDrag.axis = "up";
          } else {
            playerDrag = null;
            resetPlayerDragVisual(true);
            return;
          }
        }
        if (e.cancelable) e.preventDefault();
        playerDrag.dx = dx;
        playerDrag.dy = dy;
        if (playerDrag.axis === "x") {
          var shift = Math.max(-92, Math.min(92, dx * 0.42));
          playerTrackEl.style.transform = "translate3d(" + shift + "px, 0, 0)";
          playerTrackEl.style.opacity = String(Math.max(0.5, 1 - Math.abs(dx) / 360));
        } else {
          var lift = Math.max(-34, dy * 0.28);
          playerTrackEl.style.transform = "translate3d(0, " + lift + "px, 0)";
          playerTrackEl.style.opacity = String(Math.max(0.6, 1 + lift / 120));
        }
      }, { passive: false });

      var finishPlayerDrag = function (cancelled) {
        if (!playerDrag) return;
        var d = playerDrag;
        playerDrag = null;
        resetPlayerDragVisual(true);
        if (cancelled || !d.axis) return;
        var elapsed = Math.max(1, Date.now() - d.startTime);
        var vx = Math.abs(d.dx) / elapsed;
        var vy = Math.abs(d.dy) / elapsed;
        if (d.axis === "x" && (Math.abs(d.dx) >= 56 || (Math.abs(d.dx) >= 28 && vx > 0.45))) {
          var btn = $(d.dx < 0 ? "btnNext" : "btnPrev");
          if (btn) btn.click();
        } else if (d.axis === "up" && (d.dy <= -46 || (d.dy <= -24 && vy > 0.45))) {
          if (!document.querySelector("#mainView .now-stage")) {
            var openBtn = $("btnOpenNowPlaying");
            if (openBtn) openBtn.click();
          }
        }
        armClickGuard(420);
      };

      playerBarEl.addEventListener("touchend", function () {
        finishPlayerDrag(false);
      }, { passive: true });
      playerBarEl.addEventListener("touchcancel", function () {
        finishPlayerDrag(true);
      }, { passive: true });
    }

    // ------------------------------------------------------------------
    // DSP sheet: swipe the header down to dismiss
    // ------------------------------------------------------------------

    var dspHeadEl = dspPopoverEl ? dspPopoverEl.querySelector(".dsp-head") : null;
    var dspDrag = null;

    function resetDspDrag(animate) {
      if (!dspPopoverEl) return;
      dspPopoverEl.style.transition = animate ? "transform 180ms cubic-bezier(0.2, 0.8, 0.2, 1)" : "";
      dspPopoverEl.style.transform = "";
      if (animate) {
        setTimeout(function () {
          if (dspPopoverEl) dspPopoverEl.style.transition = "";
        }, 200);
      }
    }

    if (dspPopoverEl && dspHeadEl) {
      dspHeadEl.addEventListener("touchstart", function (e) {
        if (e.touches.length !== 1 || !isDspOpen()) {
          dspDrag = null;
          return;
        }
        var t = e.touches[0];
        dspDrag = { startX: t.clientX, startY: t.clientY, startTime: Date.now(), committed: false };
      }, { passive: true });
      dspHeadEl.addEventListener("touchmove", function (e) {
        if (!dspDrag) return;
        if (e.touches.length !== 1) {
          dspDrag = null;
          resetDspDrag(true);
          return;
        }
        var t = e.touches[0];
        var dx = t.clientX - dspDrag.startX;
        var dy = t.clientY - dspDrag.startY;
        if (!dspDrag.committed) {
          if (Math.abs(dx) < 8 && Math.abs(dy) < 8) return;
          if (dy <= 0 || Math.abs(dx) > Math.abs(dy) * 1.15) {
            dspDrag = null;
            return;
          }
          dspDrag.committed = true;
        }
        if (e.cancelable) e.preventDefault();
        dspPopoverEl.style.transition = "none";
        dspPopoverEl.style.transform = "translate3d(0, " + Math.min(220, dy * 0.6) + "px, 0)";
      }, { passive: false });
      var finishDspDrag = function (e, cancelled) {
        if (!dspDrag) return;
        var d = dspDrag;
        dspDrag = null;
        if (!d.committed) return;
        if (cancelled) {
          resetDspDrag(true);
          return;
        }
        var t = e.changedTouches && e.changedTouches[0];
        var dy = t ? t.clientY - d.startY : 0;
        var elapsed = Math.max(1, Date.now() - d.startTime);
        var shouldClose = dy > 64 || (dy > 28 && dy / elapsed > 0.45);
        resetDspDrag(true);
        if (shouldClose) closeDsp();
        armClickGuard(420);
      };
      dspHeadEl.addEventListener("touchend", function (e) {
        finishDspDrag(e, false);
      }, { passive: true });
      dspHeadEl.addEventListener("touchcancel", function (e) {
        finishDspDrag(e, true);
      }, { passive: true });
    }

    // ------------------------------------------------------------------
    // Touch scrubbing for the bottom waveform (app.js only binds mouse events)
    // ------------------------------------------------------------------

    var waveWrapEl = $("waveformWrap");
    if (waveWrapEl) {
      var waveScrubId = null;
      var wavePendingSec = null;
      var waveRaf = 0;

      var waveParseTime = function (text) {
        if (!text) return 0;
        var parts = String(text).trim().split(":");
        if (parts.length < 2) return 0;
        var total = 0;
        for (var i = 0; i < parts.length; i++) {
          var n = Number(parts[i]);
          if (!isFinite(n)) return 0;
          total = total * 60 + n;
        }
        return total;
      };

      var waveFormatTime = function (sec) {
        if (!isFinite(sec) || sec < 0) sec = 0;
        var total = Math.floor(sec);
        var hrs = Math.floor(total / 3600);
        var mins = Math.floor((total % 3600) / 60);
        var secs = total % 60;
        if (hrs > 0) return hrs + ":" + String(mins).padStart(2, "0") + ":" + String(secs).padStart(2, "0");
        return mins + ":" + String(secs).padStart(2, "0");
      };

      var waveSendSeek = function (sec) {
        try {
          window.chrome.webview.postMessage({ action: "seek", payload: { seconds: sec } });
        } catch (_) {}
      };

      var waveScheduleSeek = function (sec) {
        wavePendingSec = sec;
        if (waveRaf) return;
        waveRaf = requestAnimationFrame(function () {
          waveRaf = 0;
          var pending = wavePendingSec;
          wavePendingSec = null;
          if (pending != null) waveSendSeek(pending);
        });
      };

      var waveRatioFromX = function (clientX) {
        var rect = waveWrapEl.getBoundingClientRect();
        if (!rect.width) return 0;
        return Math.max(0, Math.min(1, (clientX - rect.left) / rect.width));
      };

      var waveApplyScrub = function (clientX, immediate) {
        var dur = waveParseTime($("timeDuration") ? $("timeDuration").textContent : "");
        if (dur <= 0) return;
        var ratio = waveRatioFromX(clientX);
        var target = ratio * dur;
        var elapsedEl = $("timeElapsed");
        if (elapsedEl) elapsedEl.textContent = waveFormatTime(target);
        var badge = $("waveformHoverTime");
        if (badge) {
          badge.textContent = waveFormatTime(target);
          badge.style.left = (ratio * 100) + "%";
          badge.classList.remove("hidden");
        }
        if (immediate) {
          if (waveRaf) {
            cancelAnimationFrame(waveRaf);
            waveRaf = 0;
          }
          wavePendingSec = null;
          waveSendSeek(target);
        } else {
          waveScheduleSeek(target);
        }
      };

      var waveEndScrub = function (e) {
        if (waveScrubId == null) return;
        if (e && e.pointerId != null && e.pointerId !== waveScrubId) return;
        var clientX = e && e.clientX != null ? e.clientX : null;
        if (clientX != null && e.type === "pointerup") waveApplyScrub(clientX, true);
        else if (waveRaf) {
          cancelAnimationFrame(waveRaf);
          waveRaf = 0;
          if (wavePendingSec != null) {
            waveSendSeek(wavePendingSec);
            wavePendingSec = null;
          }
        }
        waveScrubId = null;
        var badge = $("waveformHoverTime");
        if (badge) badge.classList.add("hidden");
      };

      waveWrapEl.addEventListener("pointerdown", function (e) {
        if (e.pointerType === "mouse" && e.button !== 0) return;
        if (e.pointerType === "mouse") return; // desktop mouse scrubbing is already handled by app.js
        e.preventDefault();
        e.stopPropagation();
        waveScrubId = e.pointerId;
        try {
          waveWrapEl.setPointerCapture(e.pointerId);
        } catch (_) {}
        waveApplyScrub(e.clientX, false);
      });
      waveWrapEl.addEventListener("pointermove", function (e) {
        if (waveScrubId == null || e.pointerId !== waveScrubId) return;
        e.preventDefault();
        waveApplyScrub(e.clientX, false);
      });
      waveWrapEl.addEventListener("pointerup", waveEndScrub);
      waveWrapEl.addEventListener("pointercancel", waveEndScrub);
      waveWrapEl.addEventListener("lostpointercapture", waveEndScrub);
    }

    // Full-screen Now Playing sheet: swipe down to dismiss.
    var mnpEl = $("mobileNowSheet");
    if (mnpEl) {
      var mnpDrag = null;
      var mnpResetTimer = 0;
      var mnpResetDrag = function (animate) {
        clearTimeout(mnpResetTimer);
        mnpEl.style.transition = animate ? "transform 220ms cubic-bezier(0.2, 0.8, 0.2, 1)" : "";
        mnpEl.style.transform = "";
        if (animate) {
          mnpResetTimer = setTimeout(function () {
            if (mnpEl) mnpEl.style.transition = "";
          }, 230);
        }
      };
      mnpEl.addEventListener("touchstart", function (e) {
        if (e.touches.length !== 1 || !mnpEl.classList.contains("is-open")) {
          mnpDrag = null;
          return;
        }
        var target = e.target;
        if (target.closest && target.closest("input, button, .mnp-controls, .mnp-footer, .mnp-progress")) {
          mnpDrag = null;
          return;
        }
        var t = e.touches[0];
        mnpDrag = { startX: t.clientX, startY: t.clientY, startTime: Date.now(), dy: 0, committed: false };
      }, { passive: true });
      mnpEl.addEventListener("touchmove", function (e) {
        if (!mnpDrag) return;
        if (e.touches.length !== 1) {
          mnpDrag = null;
          mnpResetDrag(true);
          return;
        }
        var t = e.touches[0];
        var dx = t.clientX - mnpDrag.startX;
        var dy = t.clientY - mnpDrag.startY;
        if (!mnpDrag.committed) {
          if (Math.abs(dx) < 8 && Math.abs(dy) < 8) return;
          if (dy <= 0 || Math.abs(dx) > Math.abs(dy) * 1.15) {
            mnpDrag = null;
            return;
          }
          mnpDrag.committed = true;
        }
        if (e.cancelable) e.preventDefault();
        mnpEl.style.transition = "none";
        mnpDrag.dy = Math.max(0, dy);
        mnpEl.style.transform = "translate3d(0, " + Math.max(0, dy * 0.85) + "px, 0)";
      }, { passive: false });
      var finishMnpDrag = function (e, cancelled) {
        if (!mnpDrag) return;
        var d = mnpDrag;
        mnpDrag = null;
        if (!d.committed) return;
        if (cancelled) {
          mnpResetDrag(true);
          return;
        }
        var t = e.changedTouches && e.changedTouches[0];
        var dy = t ? Math.max(0, t.clientY - d.startY) : d.dy;
        var elapsed = Math.max(1, Date.now() - d.startTime);
        armClickGuard(420);
        if (dy > 90 || (dy > 36 && dy / elapsed > 0.5)) {
          mnpEl.style.transition = "transform 220ms cubic-bezier(0.2, 0.8, 0.2, 1)";
          mnpEl.style.transform = "translate3d(0, 100%, 0)";
          setTimeout(function () {
            if (mnpEl) {
              mnpEl.style.transition = "";
              mnpEl.style.transform = "";
            }
            // This is a programmatic dismiss, not a fresh tap: clear the swipe guard first.
            clickGuardUntil = 0;
            var closeBtn = $("mnpClose");
            if (closeBtn) closeBtn.click();
          }, 230);
        } else {
          mnpResetDrag(true);
        }
      };
      mnpEl.addEventListener("touchend", function (e) {
        finishMnpDrag(e, false);
      }, { passive: true });
      mnpEl.addEventListener("touchcancel", function (e) {
        finishMnpDrag(e, true);
      }, { passive: true });
    }

    // Hardware / gesture back handling, called from MainActivity.
    // Order: transient overlays first, then in-app route history, then (only at root) background.
    window.__aswainHandleBack = function () {
      var mnpBack = $("mobileNowSheet");
      if (mnpBack && mnpBack.classList.contains("is-open")) {
        var mnpCloseBtn = $("mnpClose");
        if (mnpCloseBtn) mnpCloseBtn.click();
        else {
          mnpBack.classList.remove("is-open");
          mnpBack.setAttribute("aria-hidden", "true");
          document.body.classList.remove("aswain-mnp-open");
        }
        return true;
      }
      if (isNavOpen()) {
        closeNav();
        return true;
      }
      var qd = $("queueDrawer");
      if (qd && !qd.classList.contains("collapsed")) {
        var closeQ = $("btnCloseQueue");
        if (closeQ) closeQ.click();
        return true;
      }
      if (closeDsp()) return true;
      var playlistModal = $("playlistModal");
      if (playlistModal && !playlistModal.classList.contains("hidden")) {
        var closePl = $("btnClosePlaylistModal");
        if (closePl) closePl.click();
        else playlistModal.classList.add("hidden");
        return true;
      }
      var tokenModal = $("tokenModal");
      if (tokenModal && !tokenModal.classList.contains("hidden")) {
        var closeToken = $("btnCloseTokenModal");
        if (closeToken) closeToken.click();
        else tokenModal.classList.add("hidden");
        return true;
      }
      var openModal = document.querySelector(".modal-backdrop:not(.hidden)");
      if (openModal) {
        var modalClose = openModal.querySelector(".modal-close, [id^='btnClose']");
        if (modalClose) modalClose.click();
        else openModal.classList.add("hidden");
        return true;
      }
      var backBtn = $("btnNavBack");
      if (backBtn && !backBtn.disabled) {
        backBtn.click();
        return true;
      }
      return false;
    };

    // A drag used for scrolling must never be interpreted as a tap that starts playback.
    // The same touch stream also powers "pull down to dismiss" on the Now Playing screen.
    var tapStartX = 0, tapStartY = 0, tapMoved = false, tapActive = false;
    var nowPull = null;
    var nowResetTimer = 0;
    var mainViewEl = $("mainView");

    function resetNowPullVisual(animate) {
      if (!mainViewEl) return;
      var stage = mainViewEl.querySelector(".now-stage");
      if (!stage) return;
      clearTimeout(nowResetTimer);
      stage.style.transition = animate ? "transform 190ms cubic-bezier(0.2, 0.8, 0.2, 1), opacity 190ms ease" : "";
      stage.style.transform = "";
      stage.style.opacity = "";
      if (animate) {
        nowResetTimer = setTimeout(function () {
          var s = mainViewEl.querySelector(".now-stage");
          if (s) s.style.transition = "";
        }, 210);
      }
    }

    if (mainViewEl) {
      mainViewEl.addEventListener("touchstart", function (e) {
        if (e.touches.length !== 1) {
          tapActive = false;
          nowPull = null;
          return;
        }
        var t = e.touches[0];
        tapActive = true;
        tapMoved = false;
        tapStartX = t.clientX;
        tapStartY = t.clientY;
        nowPull = null;
        if (mainViewEl.querySelector(".now-stage") && mainViewEl.scrollTop <= 0) {
          var target = e.target;
          if (!(target.closest && target.closest("input, textarea, select"))) {
            nowPull = { startX: t.clientX, startY: t.clientY, startTime: Date.now(), committed: false, dy: 0 };
          }
        }
      }, { passive: true });

      mainViewEl.addEventListener("touchmove", function (e) {
        if (e.touches.length !== 1) return;
        var t = e.touches[0];
        var dx = t.clientX - tapStartX;
        var dy = t.clientY - tapStartY;
        if (tapActive && !tapMoved && (Math.abs(dx) > 12 || Math.abs(dy) > 12)) tapMoved = true;

        if (nowPull) {
          var pdx = t.clientX - nowPull.startX;
          var pdy = t.clientY - nowPull.startY;
          if (!nowPull.committed) {
            if (pdy > 10 && pdy > Math.abs(pdx) * 1.2 && mainViewEl.scrollTop <= 0) {
              nowPull.committed = true;
              syncTouchBlock();
            } else if (pdy < -8 || Math.abs(pdx) > 14) {
              nowPull = null;
              syncTouchBlock();
              return;
            } else {
              return;
            }
          }
          nowPull.dy = pdy;
          var stage = mainViewEl.querySelector(".now-stage");
          if (stage) {
            clearTimeout(nowResetTimer);
            stage.style.transition = "none";
            stage.style.transform = "translate3d(0, " + Math.max(0, Math.min(180, pdy * 0.42)) + "px, 0)";
            stage.style.opacity = String(Math.max(0.5, 1 - pdy / 560));
          }
        }
      }, { passive: true });

      var finishMainTouch = function (cancelled) {
        if (nowPull) {
          var pull = nowPull;
          nowPull = null;
          syncTouchBlock();
          if (pull.committed) {
            resetNowPullVisual(true);
            if (!cancelled) {
              var elapsed = Math.max(1, Date.now() - pull.startTime);
              var shouldBack = pull.dy >= 88 || (pull.dy >= 40 && pull.dy / elapsed > 0.5);
              if (shouldBack) {
                var backBtn = $("btnNavBack");
                if (backBtn && !backBtn.disabled) backBtn.click();
              }
            }
            armClickGuard(420);
          }
        }
        if (!tapActive) return;
        tapActive = false;
        if (!cancelled && tapMoved) armClickGuard(420);
        tapMoved = false;
      };

      mainViewEl.addEventListener("touchend", function () {
        finishMainTouch(false);
      }, { passive: true });
      mainViewEl.addEventListener("touchcancel", function () {
        finishMainTouch(true);
      }, { passive: true });
    }

    // Touch dragging for the EQ rails: app.js only binds mouse events, which do not track
    // finger movement reliably inside the Android WebView. Pointer events with capture make
    // the DSP sliders usable by touch while keeping the shared desktop UI code untouched.
    var eqRack = $("dspEqRack");
    if (eqRack) {
      var eqSendTimer = 0;
      var eqActiveBand = -1;
      var eqPending = null;

      var eqReadBands = function () {
        var bands = new Array(10);
        for (var i = 0; i < 10; i++) {
          var rail = eqRack.querySelector('[data-eq-rail="' + i + '"]');
          var v = rail ? Number(rail.getAttribute("aria-valuenow") || 0) : 0;
          bands[i] = isFinite(v) ? v : 0;
        }
        return bands;
      };

      var eqPaintBand = function (idx, db) {
        var rounded = Math.round(db * 2) / 2;
        if (rounded > 12) rounded = 12;
        if (rounded < -12) rounded = -12;
        var valEl = eqRack.querySelector('[data-eq-val="' + idx + '"]');
        var fillEl = eqRack.querySelector('[data-eq-fill="' + idx + '"]');
        var thumbEl = eqRack.querySelector('[data-eq-thumb="' + idx + '"]');
        var railEl = eqRack.querySelector('[data-eq-rail="' + idx + '"]');
        if (!valEl || !fillEl || !thumbEl || !railEl) return rounded;
        var text = rounded > 0
          ? "+" + (Math.round(rounded) === rounded ? rounded : rounded.toFixed(1))
          : (rounded < 0 ? String(Math.round(rounded) === rounded ? rounded : rounded.toFixed(1)) : "0");
        valEl.textContent = text;
        var nonZero = Math.abs(rounded) >= 0.2;
        valEl.classList.toggle("nonzero", nonZero);
        thumbEl.classList.toggle("active", nonZero);
        thumbEl.style.bottom = (((rounded + 12) / 24) * 100) + "%";
        if (rounded >= 0) {
          fillEl.classList.remove("cut");
          fillEl.style.top = "";
          fillEl.style.bottom = "50%";
          fillEl.style.height = ((rounded / 12) * 50) + "%";
        } else {
          fillEl.classList.add("cut");
          fillEl.style.bottom = "";
          fillEl.style.top = "50%";
          fillEl.style.height = ((-rounded / 12) * 50) + "%";
        }
        railEl.setAttribute("aria-valuenow", String(rounded));
        return rounded;
      };

      var eqFlush = function () {
        eqSendTimer = 0;
        var bands = eqPending || eqReadBands();
        eqPending = null;
        try {
          window.chrome.webview.postMessage({
            action: "setAudioDsp",
            payload: { eqPreset: "custom", eqBands: bands },
          });
        } catch (_) {}
      };

      var eqSchedule = function (immediate) {
        if (immediate) {
          if (eqSendTimer) clearTimeout(eqSendTimer);
          eqFlush();
        } else if (!eqSendTimer) {
          eqSendTimer = setTimeout(eqFlush, 45);
        }
      };

      var eqApplyY = function (idx, clientY, immediate) {
        var rail = eqRack.querySelector('[data-eq-rail="' + idx + '"]');
        if (!rail) return;
        var rect = rail.getBoundingClientRect();
        if (!rect.height) return;
        var ratio = 1 - Math.max(0, Math.min(1, (clientY - rect.top) / rect.height));
        var db = Math.round((ratio * 24 - 12) * 2) / 2;
        var bands = eqPending || eqReadBands();
        bands[idx] = eqPaintBand(idx, db);
        eqPending = bands;
        eqSchedule(immediate);
      };

      eqRack.addEventListener("pointerdown", function (e) {
        var t = e.target;
        var rail = t && t.closest ? t.closest(".eq-rail") : null;
        if (!rail) return;
        e.preventDefault();
        e.stopPropagation();
        eqActiveBand = Number(rail.getAttribute("data-eq-rail"));
        try {
          rail.setPointerCapture(e.pointerId);
        } catch (_) {}
        eqApplyY(eqActiveBand, e.clientY, false);
      });
      eqRack.addEventListener("pointermove", function (e) {
        if (eqActiveBand < 0) return;
        e.preventDefault();
        eqApplyY(eqActiveBand, e.clientY, false);
      });
      var eqEndDrag = function () {
        if (eqActiveBand < 0) return;
        eqActiveBand = -1;
        eqSchedule(true);
      };
      eqRack.addEventListener("pointerup", eqEndDrag);
      eqRack.addEventListener("pointercancel", eqEndDrag);
    }

    // Blur the search field after submitting so the soft keyboard drops down.
    var searchForm = $("searchForm");
    if (searchForm) {
      searchForm.addEventListener("submit", function () {
        var input = $("searchInput");
        if (input) input.blur();
      });
    }
  });
})();
