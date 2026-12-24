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
      // Swipe left on the drawer to close it.
      var startX = 0;
      var startY = 0;
      var tracking = false;
      sidebar.addEventListener(
        "touchstart",
        function (e) {
          if (!isNavOpen() || e.touches.length !== 1) return;
          startX = e.touches[0].clientX;
          startY = e.touches[0].clientY;
          tracking = true;
        },
        { passive: true }
      );
      sidebar.addEventListener(
        "touchend",
        function (e) {
          if (!tracking || e.changedTouches.length !== 1) return;
          tracking = false;
          var dx = e.changedTouches[0].clientX - startX;
          var dy = e.changedTouches[0].clientY - startY;
          if (dx < -55 && Math.abs(dx) > Math.abs(dy) * 1.4) closeNav();
        },
        { passive: true }
      );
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

    // Hardware / gesture back handling, called from MainActivity.
    // Order: transient overlays first, then in-app route history, then (only at root) background.
    window.__aswainHandleBack = function () {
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
    var tapStartX = 0, tapStartY = 0, tapMoved = false, tapActive = false, lastDragEnd = 0;
    var mainViewEl = $("mainView");
    if (mainViewEl) {
      mainViewEl.addEventListener("touchstart", function (e) {
        if (e.touches.length !== 1) { tapActive = false; return; }
        tapActive = true;
        tapMoved = false;
        tapStartX = e.touches[0].clientX;
        tapStartY = e.touches[0].clientY;
      }, { passive: true });
      mainViewEl.addEventListener("touchmove", function (e) {
        if (!tapActive || e.touches.length !== 1) return;
        var dx = e.touches[0].clientX - tapStartX;
        var dy = e.touches[0].clientY - tapStartY;
        if (Math.abs(dx) > 12 || Math.abs(dy) > 12) tapMoved = true;
      }, { passive: true });
      mainViewEl.addEventListener("touchend", function () {
        if (!tapActive) return;
        tapActive = false;
        if (tapMoved) lastDragEnd = Date.now();
      }, { passive: true });
      mainViewEl.addEventListener("touchcancel", function () {
        tapActive = false;
        tapMoved = false;
      }, { passive: true });
      document.addEventListener("click", function (e) {
        if (lastDragEnd && Date.now() - lastDragEnd < 650 && mainViewEl.contains(e.target)) {
          e.preventDefault();
          e.stopPropagation();
        }
      }, true);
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
