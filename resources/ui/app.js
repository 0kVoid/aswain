(() => {
  "use strict";

  // Android WebView runs on phone hardware: this flag switches on the aggressive
  // mobile performance path (smaller artwork, no decorative rAF, lighter canvases).
  const MOBILE_OPT = /Android/i.test(navigator.userAgent || "") && Boolean(window.chrome && window.chrome.webview);

  function mobileArtUrl(url, small) {
    if (!url) return "";
    const target = small ? "-t200x200" : "-t300x300";
    return String(url).replace(/-(?:t\d+x\d+|large|crop|small|tiny|badge|mini|original)(?=\.(?:jpe?g|png|webp))/i, target);
  }

  function parseHexRgb(hex) {
    const clean = String(hex || "").trim();
    const m = /^#([0-9a-f]{6})$/i.exec(clean);
    if (!m) return { hex: "#ff5500", r: 255, g: 85, b: 0 };
    const n = parseInt(m[1], 16);
    return {
      hex: "#" + m[1].toLowerCase(),
      r: (n >> 16) & 255,
      g: (n >> 8) & 255,
      b: n & 255,
    };
  }

  function mixRgb(r, g, b, tr, tg, tb, t) {
    const clamp = (v) => Math.max(0, Math.min(255, Math.round(v)));
    return [
      clamp(r + (tr - r) * t),
      clamp(g + (tg - g) * t),
      clamp(b + (tb - b) * t),
    ];
  }

  let activeAccentCache = { hex: "#ff5500", r: 255, g: 85, b: 0 };
  let specGradCache = { h: 0, hot: null, warm: null, idle: null };
  let specThemeRev = 0;

  function getAccentRgb() {
    return activeAccentCache;
  }

  function applyTheme(accentHex, surfaceName) {
    const surf = (surfaceName === "graphite" || surfaceName === "rose" || surfaceName === "oled" || surfaceName === "espresso")
      ? surfaceName
      : "espresso";
    const { hex, r, g, b } = parseHexRgb(accentHex);
    activeAccentCache = { hex, r, g, b };
    specGradCache = { h: 0, hot: null, warm: null, idle: null };
    specThemeRev++;

    const [hr, hg, hb] = mixRgb(r, g, b, 255, 255, 255, 0.14);
    const luma = (0.299 * r + 0.587 * g + 0.114 * b) / 255;
    const ink = luma > 0.52 ? "#0b0a09" : "#f8f6f2";

    const rootStyle = document.documentElement.style;
    rootStyle.setProperty("--accent", hex);
    rootStyle.setProperty("--accent-hover", `rgb(${hr}, ${hg}, ${hb})`);
    rootStyle.setProperty("--accent-soft", `rgba(${r}, ${g}, ${b}, 0.14)`);
    rootStyle.setProperty("--accent-border", `rgba(${r}, ${g}, ${b}, 0.38)`);
    rootStyle.setProperty("--accent-rgb", `${r}, ${g}, ${b}`);
    rootStyle.setProperty("--accent-ink", ink);

    if (surf === "espresso") {
      document.documentElement.removeAttribute("data-surface");
    } else {
      document.documentElement.setAttribute("data-surface", surf);
    }
    try {
      localStorage.setItem("soundline_theme", JSON.stringify({ accentColor: hex, themeSurface: surf }));
    } catch (_) {}
  }

  try {
    const cachedTheme = JSON.parse(localStorage.getItem("soundline_theme") || "{}");
    if (cachedTheme && (cachedTheme.accentColor || cachedTheme.themeSurface)) {
      applyTheme(cachedTheme.accentColor || "#ff5500", cachedTheme.themeSurface || "espresso");
    }
  } catch (_) {}

  function initCosmicBackdrop() {
    const shell = document.getElementById("appShell");
    if (!shell) return;
    // Phone perf mode: static CSS gradients replace the animated star canvases and pointer glow.
    if (MOBILE_OPT) return;

    const reduceMotion = typeof window.matchMedia === "function" &&
      window.matchMedia("(prefers-reduced-motion: reduce)").matches;
    const skyCanvas = document.getElementById("cosmosStars");
    const railCanvas = document.getElementById("sidebarStars");
    const MAX_DPR = 2;

    function setupCanvas(canvas) {
      if (!canvas) return null;
      const ctx = canvas.getContext("2d");
      if (!ctx) return null;
      const surface = { canvas, ctx, w: 1, h: 1, dpr: 1 };
      surface.resize = () => {
        const rect = canvas.getBoundingClientRect();
        const w = Math.max(1, Math.round(rect.width));
        const h = Math.max(1, Math.round(rect.height));
        const dpr = Math.min(MAX_DPR, window.devicePixelRatio || 1);
        if (w === surface.w && h === surface.h && dpr === surface.dpr) return false;
        surface.w = w;
        surface.h = h;
        surface.dpr = dpr;
        canvas.width = Math.max(1, Math.round(w * dpr));
        canvas.height = Math.max(1, Math.round(h * dpr));
        ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
        return true;
      };
      surface.resize();
      return surface;
    }

    const sky = setupCanvas(skyCanvas);
    const rail = setupCanvas(railCanvas);
    if (!sky && !rail) return;

    let skyStars = [];
    let skyMeteors = [];
    let railStars = [];
    let railDust = [];
    let skyMeteorTimer = 1800;
    let lastTime = 0;
    let rafId = 0;

    function seedSky() {
      if (!sky) return;
      const count = Math.max(70, Math.min(150, Math.round((sky.w * sky.h) / 16000)));
      skyStars = Array.from({ length: count }, () => {
        const depth = Math.random();
        return {
          x: Math.random() * sky.w,
          y: Math.random() * sky.h,
          r: 0.4 + depth * 1.1,
          speed: 3.5 + depth * 9,
          drift: (Math.random() - 0.5) * 1.8,
          alpha: 0.2 + depth * 0.38,
          phase: Math.random() * Math.PI * 2,
          twinkle: 0.55 + Math.random() * 1.5,
          tint: Math.random() < 0.12 ? "warm" : "cool",
        };
      });
    }

    function resetRailStar(star) {
      star.x = Math.random() * 2 - 1;
      star.y = Math.random() * 2 - 1;
      star.z = 0.99 + Math.random() * 0.07;
      star.speed = 0.00008 + Math.random() * 0.00011;
      star.phase = Math.random() * Math.PI * 2;
      star.twinkle = 0.45 + Math.random() * 1.8;
      star.hue = Math.random();
      star.bright = 0.5 + Math.random() * 0.5;
    }

    function seedRail() {
      railStars = Array.from({ length: 64 }, () => {
        const star = {};
        resetRailStar(star);
        return star;
      });
      railDust = Array.from({ length: 28 }, () => ({
        x: Math.random(),
        y: Math.random(),
        r: 0.4 + Math.random() * 0.8,
        vx: 0.004 + Math.random() * 0.012,
        vy: (Math.random() - 0.5) * 0.004,
        phase: Math.random() * Math.PI * 2,
        twinkle: 0.6 + Math.random() * 1.4,
        alpha: 0.16 + Math.random() * 0.34,
      }));
    }

    if (sky) seedSky();
    if (rail) seedRail();

    function drawSky(now, dt) {
      if (!sky) return;
      if (sky.resize()) {
        seedSky();
        skyMeteors = [];
      }
      const ctx = sky.ctx;
      const w = sky.w;
      const h = sky.h;
      const t = now / 1000;
      const seconds = dt / 1000;
      ctx.clearRect(0, 0, w, h);
      ctx.globalCompositeOperation = "lighter";

      for (const star of skyStars) {
        if (dt > 0) {
          star.x -= star.speed * seconds;
          star.y += star.drift * seconds;
          if (star.x < -8) star.x = w + 8;
          if (star.y < -8) star.y = h + 8;
          else if (star.y > h + 8) star.y = -8;
        }
        const tw = 0.62 + 0.38 * Math.sin(t * star.twinkle + star.phase);
        const alpha = star.alpha * tw;
        ctx.fillStyle = star.tint === "warm"
          ? `rgba(244, 232, 212, ${alpha.toFixed(3)})`
          : `rgba(212, 221, 238, ${alpha.toFixed(3)})`;
        ctx.beginPath();
        ctx.arc(star.x, star.y, star.r, 0, Math.PI * 2);
        ctx.fill();
        if (star.r > 1.15) {
          ctx.fillStyle = `rgba(200, 210, 232, ${(alpha * 0.12).toFixed(3)})`;
          ctx.beginPath();
          ctx.arc(star.x, star.y, star.r * 3, 0, Math.PI * 2);
          ctx.fill();
        }
      }

      if (dt > 0) {
        skyMeteorTimer -= dt;
        if (skyMeteorTimer <= 0) {
          skyMeteorTimer = 5200 + Math.random() * 6500;
          skyMeteors.push({
            x: w * (0.42 + Math.random() * 0.54),
            y: -24 - Math.random() * 48,
            vx: -(0.13 + Math.random() * 0.09),
            vy: 0.2 + Math.random() * 0.12,
            life: 0,
            maxLife: 900 + Math.random() * 600,
          });
        }
      }

      for (let i = skyMeteors.length - 1; i >= 0; i--) {
        const meteor = skyMeteors[i];
        if (dt > 0) {
          meteor.life += dt;
          meteor.x += meteor.vx * dt;
          meteor.y += meteor.vy * dt;
        }
        if (meteor.life >= meteor.maxLife || meteor.y > h + 60 || meteor.x < -80) {
          skyMeteors.splice(i, 1);
          continue;
        }
        const fade = Math.sin(Math.min(1, meteor.life / meteor.maxLife) * Math.PI);
        const tailX = meteor.x - meteor.vx * 135;
        const tailY = meteor.y - meteor.vy * 135;
        const trail = ctx.createLinearGradient(meteor.x, meteor.y, tailX, tailY);
        trail.addColorStop(0, `rgba(228, 234, 246, ${(0.62 * fade).toFixed(3)})`);
        trail.addColorStop(1, "rgba(170, 185, 215, 0)");
        ctx.strokeStyle = trail;
        ctx.lineWidth = 1.1;
        ctx.lineCap = "round";
        ctx.beginPath();
        ctx.moveTo(meteor.x, meteor.y);
        ctx.lineTo(tailX, tailY);
        ctx.stroke();
      }

      ctx.globalCompositeOperation = "source-over";
    }

    function drawRail(now, dt) {
      if (!rail) return;
      rail.resize();
      const ctx = rail.ctx;
      const w = rail.w;
      const h = rail.h;
      const t = now / 1000;
      ctx.clearRect(0, 0, w, h);

      for (const dust of railDust) {
        if (dt > 0) {
          dust.x -= dust.vx * (dt / 1000);
          dust.y += dust.vy * (dt / 1000);
          if (dust.x < -0.03) dust.x = 1.03;
          if (dust.y < -0.03) dust.y = 1.03;
          else if (dust.y > 1.03) dust.y = -0.03;
        }
        const tw = 0.55 + 0.45 * Math.sin(t * dust.twinkle + dust.phase);
        ctx.fillStyle = `rgba(206, 214, 232, ${(dust.alpha * tw).toFixed(3)})`;
        ctx.beginPath();
        ctx.arc(dust.x * w, dust.y * h, dust.r, 0, Math.PI * 2);
        ctx.fill();
      }

      ctx.globalCompositeOperation = "lighter";
      ctx.lineCap = "round";
      const cx = w * 0.5;
      const cy = h * 0.47;
      const spreadX = w * 0.46;
      const spreadY = h * 0.47;

      for (const star of railStars) {
        const prevZ = star.z;
        if (dt > 0) star.z -= star.speed * dt;
        if (star.z <= 0.07) {
          resetRailStar(star);
          continue;
        }
        const inv = 1 / star.z;
        const x = cx + star.x * spreadX * inv;
        const y = cy + star.y * spreadY * inv;
        if (x < -40 || x > w + 40 || y < -40 || y > h + 40) {
          if (dt > 0) resetRailStar(star);
          continue;
        }
        const depth = Math.min(1, Math.max(0, 1 - star.z));
        const trailZ = prevZ + star.speed * (30 + depth * 40);
        const prevInv = 1 / trailZ;
        const px = cx + star.x * spreadX * prevInv;
        const py = cy + star.y * spreadY * prevInv;
        const tw = 0.68 + 0.32 * Math.sin(t * star.twinkle + star.phase);
        const alpha = Math.min(1, (0.15 + depth * 0.92) * star.bright * tw);
        const r = 212 + Math.round(star.hue * 26);
        const g = 219 + Math.round(star.hue * 16);
        ctx.strokeStyle = `rgba(${r}, ${g}, 244, ${alpha.toFixed(3)})`;
        ctx.lineWidth = 0.5 + depth * 1.15;
        ctx.beginPath();
        ctx.moveTo(px, py);
        ctx.lineTo(x, y);
        ctx.stroke();
        if (depth > 0.46) {
          const glow = Math.max(0.4, depth * 2.5);
          ctx.fillStyle = `rgba(${r}, ${g}, 244, ${(alpha * 0.11).toFixed(3)})`;
          ctx.beginPath();
          ctx.arc(x, y, glow, 0, Math.PI * 2);
          ctx.fill();
          ctx.fillStyle = `rgba(${r}, ${g}, 244, ${(alpha * 0.82).toFixed(3)})`;
          ctx.beginPath();
          ctx.arc(x, y, 0.5 + depth * 0.85, 0, Math.PI * 2);
          ctx.fill();
        }
      }

      ctx.globalCompositeOperation = "source-over";
    }

    function frame(now) {
      rafId = 0;
      const dt = lastTime ? Math.min(48, now - lastTime) : 16;
      lastTime = now;
      const hidden = document.hidden || document.documentElement.dataset.winHidden === "1";
      if (!hidden) {
        drawSky(now, dt);
        drawRail(now, dt);
      }
      rafId = window.requestAnimationFrame(frame);
    }

    function renderStill() {
      const now = performance.now();
      drawSky(now, 0);
      drawRail(now, 0);
    }

    if (reduceMotion) {
      renderStill();
      if (typeof ResizeObserver !== "undefined") {
        const ro = new ResizeObserver(renderStill);
        if (skyCanvas) ro.observe(skyCanvas);
        if (railCanvas) ro.observe(railCanvas);
      }
    } else {
      rafId = window.requestAnimationFrame(frame);
    }

    const glassSurfaces = [
      document.getElementById("appSidebar"),
      document.querySelector(".topbar"),
      document.getElementById("playerBar"),
    ].filter(Boolean);

    glassSurfaces.forEach((surface) => {
      surface.addEventListener("pointermove", (e) => {
        const rect = surface.getBoundingClientRect();
        const x = ((e.clientX - rect.left) / Math.max(1, rect.width)) * 100;
        const y = ((e.clientY - rect.top) / Math.max(1, rect.height)) * 100;
        surface.style.setProperty("--glass-x", `${x.toFixed(1)}%`);
        surface.style.setProperty("--glass-y", `${y.toFixed(1)}%`);
      }, { passive: true });
      surface.addEventListener("pointerleave", () => {
        surface.style.removeProperty("--glass-x");
        surface.style.removeProperty("--glass-y");
      });
    });
  }

  const I18N = {
    ru: {
      navCollection: "Коллекция",
      discover: "Главная",
      mixesNav: "Дропы и миксы",
      mixLabNav: "Подбор микса",
      stream: "Подписки",
      search: "Поиск",
      nowPlayingNav: "Сейчас играет",
      openTrackPage: "Открыть страницу трека",
      openArtistProfile: "Открыть профиль исполнителя",
      closePlayer: "Закрыть плеер",
      likes: "Лайки",
      library: "Плейлисты",
      history: "История",
      settings: "Настройки",
      queue: "Очередь",
      clear: "Очистить",
      clearHistory: "Очистить историю",
      searchPlaceholder: "Поиск",
      refresh: "Обновить",
      signIn: "Войти",
      signingIn: "Вход...",
      signInFull: "Войти в SoundCloud",
      signInToken: "По токену",
      tokenSignInTitle: "Вход по OAuth-токену",
      tokenSignInDesc: "Вставьте значение cookie oauth_token из браузера для мгновенной авторизации без открытия веб-страницы входа.",
      tokenPlaceholder: "oauth_token",
      cancel: "Отмена",
      connect: "Подключить",
      signOut: "Выйти",
      guestLabel: "Гостевой режим",
      guestHint: "Подключите аккаунт для персональных миксов и лайков",
      nothingPlaying: "Выберите трек для прослушивания",
      previewTag: "Превью",
      playAll: "Слушать",
      playMix: "Слушать микс",
      playingNowTag: "Играет сейчас",
      openTracklist: "Треклист",
      madeForYouFallback: "Для вас",
      recentMixesTitle: "Недавние миксы",
      recentMixesEmpty: "Запустите любой микс, и он сразу появится здесь",
      recentTracksTitle: "Недавние треки",
      recentTracksEmpty: "Здесь появятся недавно прослушанные треки",
      allHistoryBtn: "Вся история",
      shufflePlay: "Перемешать",
      openInBrowser: "Открыть в SoundCloud",
      chartsTitle: "Чарт SoundCloud",
      chartsSub: "Актуальные треки",
      relatedTitle: "Похожие треки и микс",
      tracks: "Треки",
      playlists: "Плейлисты",
      albums: "Альбомы",
      artists: "Исполнители",
      loadMore: "Загрузить ещё",
      authNeededTitle: "Требуется вход в аккаунт",
      authNeededStream: "Войдите в свой аккаунт SoundCloud, чтобы видеть свежие треки и репосты подписок.",
      authNeededLikes: "Войдите в свой аккаунт SoundCloud, чтобы открыть библиотеку лайков.",
      authNeededLibrary: "Войдите в свой аккаунт SoundCloud, чтобы открыть плейлисты и альбомы.",
      emptyHistory: "История прослушивания пока пуста",
      emptySearch: "Введите запрос в строку поиска сверху",
      emptyNowPlaying: "Выберите любой трек в обзоре или поиске, чтобы открыть экран воспроизведения",
      noResults: "Ничего не найдено",
      settingsPlayback: "Воспроизведение и эквалайзер",
      settingsNetwork: "Сеть и авто-обход РФ",
      settingsApp: "Интеграции и система",
      settingsShortcuts: "Клавиатура и мышь",
      audioDevice: "Устройство вывода",
      language: "Язык интерфейса",
      globalHotkeys: "Глобальные медиаклавиши",
      discordRpc: "Активность Discord",
      discordRpcHint: "Показывает текущий трек, паузу или активный раздел меню",
      networkModeLabel: "Режим подключения",
      networkModeHint: "В режиме «Авто» при блокировке в РФ включается DoH + SNI-фрагментация без VPN",
      netAutoOpt: "Авто (РФ-обход без VPN)",
      netBypassOpt: "Всегда Anti-DPI (DoH + SNI Split)",
      netDirectOpt: "Только прямое подключение",
      netCustomOpt: "Свой HTTP-прокси",
      customProxyLabel: "Адрес HTTP-прокси",
      customProxyHint: "Например: 127.0.0.1:2080",
      checkNetworkBtn: "Проверить связь",
      browserCheckBtn: "Окно SoundCloud",
      browserCheckAction: "Проверить",
      clearCache: "Очистить кэш",
      account: "Аккаунт",
      updateTitle: "Обновления",
      updateVersion: "Версия {v}",
      updateChecking: "Проверяем обновления…",
      updateUpToDate: "Установлена последняя версия",
      updateAvailableHint: "Доступна версия {v} (установлена {cur})",
      updateCheckFailed: "Не удалось проверить обновления",
      checkUpdatesBtn: "Проверить",
      downloadBtn: "Скачать",
      installUpdateBtn: "Установить",
      updateDownloading: "Скачиваем обновление… {p}%",
      updateReadyHint: "Обновление скачано и готово к установке",
      updateInstalling: "Устанавливаем обновление…",
      updateDownloadFailed: "Не удалось скачать обновление",
      updateToast: "Доступно обновление {v}",
      playPause: "Воспроизведение / пауза",
      next: "Следующий",
      previous: "Предыдущий",
      shuffle: "Перемешать",
      repeat: "Повтор",
      like: "Нравится",
      liked: "В лайках",
      station: "Радио по треку",
      playNext: "Следующим в очередь",
      mute: "Без звука",
      scPlayPause: "Пауза / воспроизведение",
      scSeek: "Перемотка −5 / +5 сек",
      scMute: "Выключить звук",
      scLike: "Лайк текущему треку",
      scSearch: "Перейти к поиску",
      scMouseNav: "Назад / вперёд по страницам",
      repostBy: "Репост:",
      mixLabel: "Микс",
      personalMixLabel: "Персональный микс",
      stationMixLabel: "Радио по треку",
      artistStationLabel: "Станция артиста",
      pickerLabel: "Подборка слушателя",
      albumLabel: "Альбом",
      playlistLabel: "Плейлист",
      artistLabel: "Исполнитель",
      trackLabel: "Трек",
      playsWord: "прослушиваний",
      dspTitle: "Аудиопроцессор",
      eqDefault: "Обычный",
      eqVoice: "Голос",
      eqBass: "Басс",
      eqClub: "Клуб",
      eqCustom: "Свой",
      eqReset: "Сбросить",
      dspBoostLabel: "Усиление",
      dspReverbLabel: "Реверберация",
      dspSpeedLabel: "Скорость",
      dspPitchLock: "Тональность",
      dspCrossfadeLabel: "Crossfade",
      dspNormLabel: "Авто-громкость",
      spectrumTitle: "Аудиоспектр",
      lyricsTitle: "Текст песни",
      lyricsLoading: "Ищем текст…",
      lyricsInstrumental: "Инструментал — без слов",
      lyricsNotFound: "Текст не найден",
      lyricsError: "Не удалось загрузить текст",
      lyricsRetry: "Повторить",
      lyricsFollow: "Следовать",
      lyricsSearched: "Искали",
      lyricsSource: "Текст: LRCLIB",
      crossfadeOff: "Выкл",
      crossfadeSec: "с",
      normalizeSetting: "Авто-громкость (нормализация)",
      normalizeHint: "Выравнивает резкие перепады громкости между треками",
      crossfadeSetting: "Плавный переход (Crossfade)",
      fromContextPrefix: "Из:",
      continuePlayback: "Продолжить",
      pausePlayback: "Пауза",
      copyLink: "Копировать ссылку",
      trackDescTitle: "Описание",
      noDescription: "Описание отсутствует",
      readMore: "Читать полностью",
      showLess: "Свернуть",
      commentsTitle: "Комментарии",
      noComments: "Комментариев пока нет",
      commentsError: "Не удалось загрузить комментарии",
      waveTab: "Моя волна",
      followingTab: "Подписки",
      waveKicker: "Бесконечный поток по вашим интересам",
      wavePlayingTag: "В эфире • Бесконечный поток",
      waveTitle: "Моя волна",
      startWaveBtn: "Запустить волну",
      waveBasisLikes: "Подобрано на основе ваших лайков, истории и миксов",
      waveBasisHistory: "Подобрано на основе недавно прослушанных треков",
      waveBasisFollowing: "На основе ваших подписок и рекомендаций SoundCloud",
      waveBasisMixes: "На основе персональных миксов и похожих треков",
      waveBasisCharts: "Стартовая подборка чартов — лайкните или включите трек для точной настройки",
      waveErrorTitle: "Не удалось загрузить волну",
      waveEmpty: "Не удалось подобрать треки прямо сейчас. Нажмите «Обновить»",
      emptyStream: "В ленте подписок пока пусто. Подпишитесь на артистов в SoundCloud или включите «Мою волну»",
      streamErrorTitle: "Не удалось загрузить ленту",
      streamPlaylistsTitle: "Плейлисты и альбомы",
      tasteBasedOn: "Ваш профиль вкуса:",
      streamSummaryFmt: "В ленте: {tracks} треков · {playlists} плейлистов",
      retry: "Повторить",
      refreshing: "Обновление...",
      offlineNav: "Офлайн",
      statsNav: "Статистика",
      miniPlayer: "Мини-плеер",
      miniExpand: "Полное окно",
      addToPlaylist: "В плейлист",
      addToPlaylistTitle: "Добавить в плейлист",
      newPlaylistHeading: "Новый плейлист",
      newPlaylistPlaceholder: "Название плейлиста",
      newPlaylistBtn: "Новый плейлист",
      createBtn: "Создать",
      publicPlaylistLabel: "Публичный плейлист",
      noOwnPlaylists: "У вас пока нет своих плейлистов — создайте первый ниже",
      followBtn: "Подписаться",
      followingBtn: "Вы подписаны",
      follow: "Подписаться",
      followingArtist: "Вы подписаны",
      repostBtn: "Репост",
      repostedBtn: "Репостнуто",
      repost: "Репост",
      reposted: "Репостнуто",
      offlineSaveBtn: "Офлайн",
      offlineSavedBtn: "В офлайне",
      removeOfflineBtn: "Удалить из офлайна",
      exportBtn: "Экспорт",
      removeFromPlBtn: "Удалить из плейлиста",
      commentsTab: "Комментарии",
      relatedTab: "Похожие треки",
      commentPlaceholder: "Комментарий на текущем моменте...",
      commentPostBtn: "Отправить",
      commentSignInHint: "Войдите в аккаунт SoundCloud, чтобы оставлять комментарии с таймкодами",
      emptyComments: "Пока нет комментариев — станьте первым",
      emptyOffline: "Офлайн-библиотека пуста",
      emptyOfflineHint: "Сохраняйте любые треки кнопкой скачивания, чтобы слушать их локально без интернета",
      filterPlaceholder: "Фильтр по названию или артисту",
      noFilteredTracks: "По этому фильтру ничего не найдено",
      openLikesBtn: "Открыть лайки",
      openDiscoverBtn: "Перейти в обзор",
      openWaveBtn: "Включить «Мою волну»",
      offlineDiskWord: "на диске",
      emptyStats: "Статистика пока пуста — послушайте несколько треков или миксов",
      statsClearBtn: "Сбросить",
      statsTotalPlays: "Всего прослушиваний",
      statsTotalTime: "Время в плеере",
      statsUniqueLabel: "Треков / артистов",
      statsTopTracks: "Топ треков",
      statsTopArtists: "Топ артистов",
      statsTopMixes: "Топ миксов и плейлистов",
      navGroupDiscover: "Обзор",
      navGroupLibrary: "Медиатека",
      sidebarToggleTip: "Свернуть или развернуть меню",
      discoverSub: "Персональные миксы, новинки и недавняя история",
      djDeckALabel: "Дека A",
      djDeckBLabel: "Дека B",
      djMixerTitle: "2-кан. микшер",
      djChALabel: "Кан. A",
      djChBLabel: "Кан. B",
      minimizeToTraySetting: "Сворачивать в трей при закрытии",
      minimizeToTrayHint: "Иконка aswain остаётся в области уведомлений Windows",
      customHotkeysSection: "Глобальные горячие клавиши (поверх любых окон и игр)",
      customHotkeysToggle: "Включить свои комбинации",
      hkPlayPauseLabel: "Пуск / Пауза",
      hkNextLabel: "Следующий трек",
      hkPrevLabel: "Предыдущий трек",
      hkLikeLabel: "Лайк текущему треку",
      hkMiniModeLabel: "Мини-плеер",
      hkRecordPrompt: "Нажмите комбинацию...",
      dislikeTrack: "Не моё",
      dislikedSetting: "Скрытые в «Моей волне» треки",
      dislikedCountHint: "Скрыто треков:",
      resetDisliked: "Сбросить",
      createPlaylist: "Создать плейлист",
      createPlaylistBtn: "Создать",
      playlistNamePlaceholder: "Название нового плейлиста",
      playlistPublicOpt: "Публичный плейлист",
      removeFromPlaylist: "Убрать из плейлиста",
      deletePlaylist: "Удалить плейлист",
      confirmDeletePlaylist: "Точно удалить?",
      emptyPlaylists: "У вас пока нет плейлистов",
      noOwnPlaylistsHint: "Своих плейлистов пока нет — создайте новый ниже",
      loadingPlaylists: "Загружаем плейлисты",
      commentAtTime: "Привязать к",
      sendComment: "Отправить",
      deleteComment: "Удалить",
      signInToComment: "Войдите в аккаунт SoundCloud, чтобы оставлять комментарии",
      ownPlaylistLabel: "Мой плейлист",
      privateLabel: "Приватный",
      genreExploreLabel: "Быстрый поиск по жанрам",
      allMixesBtn: "Все миксы",
      mixesTitle: "Дропы и миксы",
      mixesSub: "Daily Drops, персональные волны и недавние подборки",
      dailyDropsSection: "Daily Drops и волны дня",
      yourMixesSection: "Персональные миксы",
      chartMixesSection: "Жанры и тренды",
      mixesSignInHint: "Войдите в SoundCloud, чтобы подтянуть персональные Daily Drops",
      mixLabTitle: "Подбор микса по треку",
      mixLabSub: "Введите название трека или выберите референсы — соберём похожие треки без лишних повторов",
      mixLabPlaceholder: "Название трека или артист",
      mixLabBuildBtn: "Собрать микс",
      mixLabPickBtn: "Найти треки",
      mixLabUseNowBtn: "Взять текущий",
      mixLabSeedsLabel: "Выбранные треки",
      mixLabCandidatesTitle: "Выберите треки-референсы",
      mixLabAddSeed: "+ В основу",
      mixLabInSeeds: "В основе",
      mixLabInstantBuild: "Собрать сразу",
      mixLabSavedTab: "Сохранённые",
      mixLabHistoryTab: "История сборок",
      mixLabSaveBtn: "Сохранить сборник",
      mixLabSavedActiveBtn: "Сохранён",
      mixLabRegenBtn: "Пересобрать",
      mixLabSeedPrefix: "На основе:",
      mixLabEmptyTitle: "Соберите микс под трек",
      mixLabEmptyDesc: "Введите название трека или выберите несколько референсов — мы соберём похожую по стилю подборку",
      mixLabSavedEmpty: "Сохранённых сборников пока нет",
      mixLabHistoryEmpty: "История сборок пока пуста",
      mixLabDeleteSaved: "Убрать из сохранённых",
      mixLabSeedAction: "Собрать микс похожих",
      mixLabGenerating: "Ищем похожие треки и собираем микс...",
      mixLabQuickSeedsLabel: "Быстрый выбор из недавних",
      mixLabBuildNewBtn: "Новый подбор",
      tasteSyncFmt: "Профиль вкуса: {time} · обновление каждые 12 ч",
      tasteSyncBtn: "Обновить вкус",
      signInShort: "Войти",
      tokenShort: "Токен",
      waveModeTaste: "В мой вкус",
      waveModeDiscovery: "Открытия",
      waveModeCurrent: "По текущему треку",
      waveDnaLabel: "Настроено по:",
      waveKickerLive: "В ЭФИРЕ",
      waveKickerReady: "ПЕРСОНАЛЬНЫЙ ПОТОК",
      mixLabQuickPickTitle: "Быстрый выбор из недавних и лайков",
      mixLabEmptyHint: "Выберите референс-треки выше или введите артиста и настроение — плеер подберёт цельный микс без лишнего шума.",
      mixLabNowSeedBadge: "Играет",
      accountsTitle: "Аккаунты",
      accountsSection: "Аккаунты и сессии",
      addAccount: "Добавить аккаунт",
      switchAccount: "Переключить",
      activeAccountBadge: "Активен",
      removeSavedAccount: "Удалить из списка",
      savedAccountsLabel: "акк.",
      settingsAppearance: "Оформление и цвета",
      themeSurfaceLabel: "Фон интерфейса",
      settingsAppearanceHint: "Палитра: графит #292929 и пастельно-розовый #C88E9B",
      surfaceEspresso: "Космос",
      surfaceGraphite: "Графит",
      surfaceRose: "Пудра",
      surfaceOled: "OLED",
      accentColorLabel: "Акцентный цвет",
      accentColorHint: "Подсветка активных элементов и переключателей",
      customColorLabel: "Свой",
      resetColorBtn: "По умолчанию",
    },
    en: {
      navCollection: "Library",
      discover: "Home",
      mixesNav: "Drops & Mixes",
      mixLabNav: "Mix Lab",
      stream: "Following",
      search: "Search",
      nowPlayingNav: "Now playing",
      openTrackPage: "Open track page",
      openArtistProfile: "Open artist profile",
      closePlayer: "Close player",
      likes: "Likes",
      library: "Playlists",
      history: "History",
      settings: "Settings",
      queue: "Queue",
      clear: "Clear",
      clearHistory: "Clear history",
      searchPlaceholder: "Search",
      refresh: "Refresh",
      signIn: "Sign in",
      signingIn: "Signing in...",
      signInFull: "Sign in to SoundCloud",
      signInToken: "Use token",
      tokenSignInTitle: "Sign in with OAuth token",
      tokenSignInDesc: "Paste your SoundCloud oauth_token cookie value for instant authentication without loading the web login page.",
      tokenPlaceholder: "oauth_token",
      cancel: "Cancel",
      connect: "Connect",
      signOut: "Sign out",
      guestLabel: "Guest mode",
      guestHint: "Connect account for personal mixes and likes",
      nothingPlaying: "Select a track to listen",
      previewTag: "Preview",
      playAll: "Play all",
      playMix: "Play mix",
      playingNowTag: "Playing now",
      openTracklist: "Tracklist",
      madeForYouFallback: "Made for you",
      recentMixesTitle: "Recent mixes",
      recentMixesEmpty: "Play any mix and it will appear here right away",
      recentTracksTitle: "Recent tracks",
      recentTracksEmpty: "Recently played tracks will appear here",
      allHistoryBtn: "Full history",
      shufflePlay: "Shuffle",
      openInBrowser: "Open on SoundCloud",
      chartsTitle: "SoundCloud chart",
      chartsSub: "Trending tracks",
      relatedTitle: "Related tracks & mix",
      tracks: "Tracks",
      playlists: "Playlists",
      albums: "Albums",
      artists: "Artists",
      loadMore: "Load more",
      authNeededTitle: "Sign in required",
      authNeededStream: "Sign in to your SoundCloud account to view tracks and reposts from people you follow.",
      authNeededLikes: "Sign in to your SoundCloud account to view your liked tracks.",
      authNeededLibrary: "Sign in to your SoundCloud account to access your playlists and albums.",
      emptyHistory: "Listening history is empty",
      emptySearch: "Enter a query in the search bar above",
      emptyNowPlaying: "Select any track in Discover or Search to open the player view",
      noResults: "Nothing found",
      settingsPlayback: "Audio and equalizer",
      settingsNetwork: "Network & RU Auto-Bypass",
      settingsApp: "Integrations and system",
      settingsShortcuts: "Keyboard and mouse",
      audioDevice: "Output device",
      language: "Interface language",
      globalHotkeys: "Global media keys",
      discordRpc: "Discord Rich Presence",
      discordRpcHint: "Shows active track, paused state, or browsing menu",
      networkModeLabel: "Connection mode",
      networkModeHint: "Auto mode engages DoH + SNI fragmentation when ISP DPI blocks SoundCloud",
      netAutoOpt: "Auto (RU Bypass without VPN)",
      netBypassOpt: "Always Anti-DPI (DoH + SNI Split)",
      netDirectOpt: "Direct only",
      netCustomOpt: "Custom HTTP proxy",
      customProxyLabel: "HTTP proxy address",
      customProxyHint: "Example: 127.0.0.1:2080",
      checkNetworkBtn: "Test connection",
      browserCheckBtn: "Open SoundCloud",
      browserCheckAction: "Verify",
      clearCache: "Clear cache",
      account: "Account",
      updateTitle: "Updates",
      updateVersion: "Version {v}",
      updateChecking: "Checking for updates…",
      updateUpToDate: "You are on the latest version",
      updateAvailableHint: "Version {v} is available (installed {cur})",
      updateCheckFailed: "Could not check for updates",
      checkUpdatesBtn: "Check",
      downloadBtn: "Download",
      installUpdateBtn: "Install",
      updateDownloading: "Downloading update… {p}%",
      updateReadyHint: "Update downloaded and ready to install",
      updateInstalling: "Installing update…",
      updateDownloadFailed: "Could not download update",
      updateToast: "Update {v} is available",
      playPause: "Play / pause",
      next: "Next",
      previous: "Previous",
      shuffle: "Shuffle",
      repeat: "Repeat",
      like: "Like",
      liked: "Liked",
      station: "Track station",
      playNext: "Play next",
      mute: "Mute",
      scPlayPause: "Play / pause",
      scSeek: "Seek −5 / +5 sec",
      scMute: "Mute audio",
      scLike: "Like current track",
      scSearch: "Focus search",
      scMouseNav: "Back / forward navigation",
      repostBy: "Repost:",
      mixLabel: "Mix",
      personalMixLabel: "Personal mix",
      stationMixLabel: "Track radio",
      artistStationLabel: "Artist station",
      pickerLabel: "Listener picks",
      albumLabel: "Album",
      playlistLabel: "Playlist",
      artistLabel: "Artist",
      trackLabel: "Track",
      playsWord: "plays",
      dspTitle: "Sound Studio",
      eqDefault: "Flat",
      eqVoice: "Voice",
      eqBass: "Bass",
      eqClub: "Club",
      eqCustom: "Custom",
      eqReset: "Reset",
      dspBoostLabel: "Gain boost",
      dspReverbLabel: "Reverb",
      dspSpeedLabel: "Speed",
      dspPitchLock: "Keep pitch",
      dspCrossfadeLabel: "Crossfade",
      dspNormLabel: "Auto-level",
      spectrumTitle: "Studio spectrum",
      lyricsTitle: "Lyrics",
      lyricsLoading: "Looking up lyrics…",
      lyricsInstrumental: "Instrumental — no lyrics",
      lyricsNotFound: "Lyrics not found",
      lyricsError: "Couldn't load lyrics",
      lyricsRetry: "Retry",
      lyricsFollow: "Follow",
      lyricsSearched: "Searched",
      lyricsSource: "Lyrics: LRCLIB",
      navGroupDiscover: "Discover",
      navGroupLibrary: "Library",
      sidebarToggleTip: "Collapse or expand sidebar",
      discoverSub: "Personal mixes, fresh drops, and recent listening",
      djDeckALabel: "Deck A",
      djDeckBLabel: "Deck B",
      djMixerTitle: "2-ch mixer",
      djChALabel: "Ch A",
      djChBLabel: "Ch B",
      crossfadeOff: "Off",
      crossfadeSec: "s",
      normalizeSetting: "Auto-level loudness",
      normalizeHint: "Evens out loudness differences between tracks",
      crossfadeSetting: "Track crossfade",
      fromContextPrefix: "From:",
      continuePlayback: "Resume",
      pausePlayback: "Pause",
      copyLink: "Copy link",
      trackDescTitle: "Description",
      noDescription: "No description provided",
      readMore: "Read more",
      showLess: "Show less",
      commentsTitle: "Comments",
      noComments: "No comments yet",
      commentsError: "Failed to load comments",
      waveTab: "My Wave",
      followingTab: "Following",
      waveKicker: "Infinite personalized stream",
      wavePlayingTag: "Live • Infinite stream",
      waveTitle: "My Wave",
      startWaveBtn: "Start Wave",
      waveBasisLikes: "Tuned to your likes, history, and mixes",
      waveBasisHistory: "Tuned to your recently played tracks",
      waveBasisFollowing: "Tuned to your followed artists and similar tracks",
      waveBasisMixes: "Tuned to your personalized mixes and related tracks",
      waveBasisCharts: "Starter chart mix — like or play a track to personalize",
      waveErrorTitle: "Failed to load My Wave",
      waveEmpty: "Could not load tracks right now. Click Refresh",
      emptyStream: "Your following stream is empty. Follow artists on SoundCloud or switch to My Wave",
      streamErrorTitle: "Failed to load stream",
      streamPlaylistsTitle: "Playlists & albums",
      tasteBasedOn: "Your taste profile:",
      streamSummaryFmt: "In your feed: {tracks} tracks · {playlists} playlists",
      retry: "Retry",
      refreshing: "Refreshing...",
      offlineNav: "Offline",
      statsNav: "Stats",
      miniPlayer: "Mini-player",
      miniExpand: "Expand window",
      addToPlaylist: "Add to playlist",
      addToPlaylistTitle: "Add to playlist",
      newPlaylistHeading: "Create new playlist",
      newPlaylistPlaceholder: "Playlist title",
      newPlaylistBtn: "New playlist",
      createBtn: "Create",
      publicPlaylistLabel: "Public playlist",
      noOwnPlaylists: "No personal playlists yet — create your first one below",
      followBtn: "Follow",
      followingBtn: "Following",
      follow: "Follow",
      followingArtist: "Following",
      repostBtn: "Repost",
      repostedBtn: "Reposted",
      repost: "Repost",
      reposted: "Reposted",
      offlineSaveBtn: "Offline",
      offlineSavedBtn: "Saved offline",
      removeOfflineBtn: "Remove offline copy",
      exportBtn: "Export",
      removeFromPlBtn: "Remove from playlist",
      commentsTab: "Comments",
      relatedTab: "Related tracks",
      commentPlaceholder: "Comment at current timestamp...",
      commentPostBtn: "Post",
      commentSignInHint: "Sign in to your SoundCloud account to post timed comments",
      emptyComments: "No comments yet — be the first",
      emptyOffline: "Offline library is empty",
      emptyOfflineHint: "Save tracks with the offline button to play them locally without an internet connection",
      filterPlaceholder: "Filter by title or artist",
      noFilteredTracks: "No tracks match your filter",
      openLikesBtn: "Open Likes",
      openDiscoverBtn: "Browse Discover",
      openWaveBtn: "Play My Wave",
      offlineDiskWord: "on disk",
      emptyStats: "No listening stats yet — play a few tracks or mixes",
      statsClearBtn: "Reset",
      statsTotalPlays: "Total plays",
      statsTotalTime: "Time listened",
      statsUniqueLabel: "Tracks / artists",
      statsTopTracks: "Top tracks",
      statsTopArtists: "Top artists",
      statsTopMixes: "Top mixes & playlists",
      minimizeToTraySetting: "Minimize to system tray on close",
      minimizeToTrayHint: "Keeps aswain running in the Windows notification tray",
      customHotkeysSection: "Global hotkeys (work over games & fullscreen apps)",
      customHotkeysToggle: "Enable custom shortcuts",
      hkPlayPauseLabel: "Play / Pause",
      hkNextLabel: "Next track",
      hkPrevLabel: "Previous track",
      hkLikeLabel: "Like current track",
      hkMiniModeLabel: "Mini-player",
      hkRecordPrompt: "Press keys...",
      dislikeTrack: "Not for me",
      dislikedSetting: "Hidden in My Wave",
      dislikedCountHint: "Hidden tracks:",
      resetDisliked: "Reset",
      createPlaylist: "Create playlist",
      createPlaylistBtn: "Create",
      playlistNamePlaceholder: "New playlist title",
      playlistPublicOpt: "Public playlist",
      removeFromPlaylist: "Remove from playlist",
      deletePlaylist: "Delete playlist",
      confirmDeletePlaylist: "Delete forever?",
      emptyPlaylists: "No playlists yet",
      noOwnPlaylistsHint: "No personal playlists yet — create one below",
      loadingPlaylists: "Loading playlists",
      commentAtTime: "Timestamp at",
      sendComment: "Post",
      deleteComment: "Delete",
      signInToComment: "Sign in to SoundCloud to post comments",
      ownPlaylistLabel: "Your playlist",
      privateLabel: "Private",
      genreExploreLabel: "Quick genres",
      allMixesBtn: "All mixes",
      mixesTitle: "Daily Drops & Mixes",
      mixesSub: "Daily Drops, personal mixes, and recent sessions",
      dailyDropsSection: "Daily Drops & Made for you",
      yourMixesSection: "Personal mixes",
      chartMixesSection: "Genres & trending",
      mixesSignInHint: "Sign in to SoundCloud to refresh your Daily Drops",
      mixLabTitle: "Track-seeded mix studio",
      mixLabSub: "Enter a track name or select seed tracks to build a diverse similar-style collection",
      mixLabPlaceholder: "Track title or artist",
      mixLabBuildBtn: "Build mix",
      mixLabPickBtn: "Find tracks",
      mixLabUseNowBtn: "Use playing",
      mixLabSeedsLabel: "Selected seeds",
      mixLabCandidatesTitle: "Pick reference tracks",
      mixLabAddSeed: "+ Seed",
      mixLabInSeeds: "Selected",
      mixLabInstantBuild: "Build now",
      mixLabSavedTab: "Saved",
      mixLabHistoryTab: "History",
      mixLabSaveBtn: "Save collection",
      mixLabSavedActiveBtn: "Saved",
      mixLabRegenBtn: "Rebuild",
      mixLabSeedPrefix: "Based on:",
      mixLabEmptyTitle: "Build a track-seeded mix",
      mixLabEmptyDesc: "Enter a track title or pick reference tracks to assemble a cohesive similar-style collection",
      mixLabSavedEmpty: "No saved collections yet",
      mixLabHistoryEmpty: "Mix build history is empty",
      mixLabDeleteSaved: "Remove saved",
      mixLabSeedAction: "Build style mix",
      mixLabGenerating: "Finding similar tracks and building mix...",
      mixLabQuickSeedsLabel: "Quick add from recent",
      mixLabBuildNewBtn: "New mix",
      tasteSyncFmt: "Taste sync: {time} · auto every 12h",
      tasteSyncBtn: "Refresh taste",
      signInShort: "Sign in",
      tokenShort: "Token",
      waveModeTaste: "For your taste",
      waveModeDiscovery: "Discovery",
      waveModeCurrent: "Based on current track",
      waveDnaLabel: "Tuned from:",
      waveKickerLive: "ON AIR",
      waveKickerReady: "PERSONAL STREAM",
      mixLabQuickPickTitle: "Quick seeds from recent & likes",
      mixLabEmptyHint: "Select reference tracks above or enter an artist/genre to build a coherent mix.",
      mixLabNowSeedBadge: "Playing",
      accountsTitle: "Accounts",
      accountsSection: "Accounts & sessions",
      addAccount: "Add account",
      switchAccount: "Switch",
      activeAccountBadge: "Active",
      removeSavedAccount: "Remove saved",
      savedAccountsLabel: "acc",
      settingsAppearance: "Appearance & colors",
      themeSurfaceLabel: "Surface theme",
      settingsAppearanceHint: "Palette: graphite #292929 and pastel rose #C88E9B",
      surfaceEspresso: "Cosmos",
      surfaceGraphite: "Graphite",
      surfaceRose: "Dusty rose",
      surfaceOled: "OLED",
      accentColorLabel: "Accent color",
      accentColorHint: "Highlight for active items and switches",
      customColorLabel: "Custom",
      resetColorBtn: "Default",
    },
  };

  const state = {
    lang: "ru",
    user: null,
    accounts: [],
    accountPopoverOpen: false,
    authModalOpen: false,
    windowMaximized: false,
    miniMode: false,
    settings: {
      volume: 0.85,
      muted: false,
      boostPercent: 100,
      eqPreset: "default",
      eqBands: new Array(10).fill(0),
      playbackSpeed: 1.0,
      preservePitch: true,
      reverbPercent: 0,
      normalizeVolume: false,
      crossfadeSeconds: 0,
      audioDeviceId: "",
      language: "ru",
      accentColor: "#ff5500",
      themeSurface: "espresso",
      cacheMaxMb: 128,
      globalMediaKeys: true,
      minimizeToTray: true,
      customHotkeysEnabled: true,
      hkPlayPause: "Ctrl+Alt+P",
      hkNext: "Ctrl+Alt+Right",
      hkPrev: "Ctrl+Alt+Left",
      hkLike: "Ctrl+Alt+L",
      hkMiniMode: "Ctrl+Alt+M",
      discordRpc: true,
      discordClientId: "802958833214423081",
      networkMode: "auto",
      customProxy: "",
    },
    network: {
      mode: "auto",
      bypassActive: false,
      customProxyActive: false,
      checked: false,
      soundcloudOk: true,
      apiOk: true,
      cdnOk: true,
      latencyMs: 0,
      summary: "",
    },
    audioDevices: [],
    cacheBytes: 0,
    view: "discover",
    routeStack: [{ view: "discover" }],
    routeIndex: 0,
    discover: { sections: [], charts: [], loading: true, error: "" },
    recentMixes: { mixes: [], loading: false },
    wave: { tracks: [], basis: "charts", waveMode: "taste", tasteArtists: [], tasteGenres: [], loadedAt: 0, loading: false, error: "" },
    tasteProfile: { updatedAtSec: 0, nextRefreshSec: 0, intervalHours: 12, artists: [], genres: [] },
    stream: { tracks: [], playlists: [], nextHref: "", loadedAt: 0, loading: false, error: "" },
    tasteDirty: false,
    likes: { tracks: [], nextHref: "", loading: false, error: "" },
    library: { playlists: [], loading: false, error: "" },
    history: { tracks: [], loading: false, error: "" },
    offline: { tracks: [], totalBytes: 0, loading: false },
    stats: { totalPlays: 0, totalDurationMs: 0, uniqueTracks: 0, uniqueArtists: 0, topTracks: [], topArtists: [], topMixes: [], loading: false },
    search: { query: "", category: "tracks", tracks: [], playlists: [], users: [], nextHref: "", loading: false, error: "" },
    mixLab: {
      query: "",
      seeds: [],
      candidates: [],
      candidatesLoading: false,
      activeMix: null,
      loading: false,
      railTab: "saved",
      savedMixes: [],
      mixHistory: [],
    },
    filters: { likes: "", history: "", offline: "", playlist: "" },
    playlistDetail: { data: null, loading: false, error: "" },
    artistDetail: { user: null, tracks: [], playlists: [], loading: false, error: "" },
    related: { trackId: 0, tracks: [], loading: false },
    comments: { trackId: 0, items: [], nextHref: "", loading: false, error: "" },
    nowTab: "related",
    playlistModalTrack: null,
    recordingHotkeyKey: "",
    descExpanded: false,
    queue: { tracks: [], currentIndex: -1, shuffle: false, repeat: "off" },
    playbackContext: null,
    nowPlaying: null,
    isSnipped: false,
    codecLabel: "",
    progress: { state: "idle", positionSec: 0, durationSec: 0, bufferedSec: 0, errorMessage: "" },
    waveform: [],
    waveformTrackId: 0,
    queueOpen: false,
    hoverRatio: null,
    draggingWaveform: false,
    miniHoverRatio: null,
    draggingMiniWaveform: false,
    mnpSeeking: false,
    pendingLikes: new Set(),
    followedArtists: new Set(),
    repostedTracks: new Set(),
    dislikedTracks: new Set(),
    dislikedCount: 0,
    playlistModalTrack: null,
    djMixEnabled: false,
    dj: {
      active: false,
      searchLoading: false,
      decks: [
        {
          loaded: false, loading: false, playing: false, error: "", track: null,
          codecLabel: "", bpm: 122, bpmSource: "", waveform: [], durationSec: 0,
          positionSec: 0, bufferedSec: 0, cueSec: 0, vuLevel: 0, tempoRatio: 1,
          preservePitch: true, syncPosSec: 0, syncPerf: 0,
        },
        {
          loaded: false, loading: false, playing: false, error: "", track: null,
          codecLabel: "", bpm: 122, bpmSource: "", waveform: [], durationSec: 0,
          positionSec: 0, bufferedSec: 0, cueSec: 0, vuLevel: 0, tempoRatio: 1,
          preservePitch: true, syncPosSec: 0, syncPerf: 0,
        },
      ],
    },
    spectrumBars: new Array(64).fill(0),
    spectrumTarget: new Array(64).fill(0),
    appVersion: "",
    updateInfo: { status: "idle", currentVersion: "", latestVersion: "", url: "", downloadUrl: "", progress: 0 },
    updateSeenVersion: "",
    spectrumPeaks: new Array(64).fill(0),
    spectrumCount: 24,
    spectrumRafId: 0,
    lyrics: { trackId: 0, state: "idle", title: "", artist: "", lines: [], match: null, offset: 0, searched: null },
    lyricsFollow: true,
    lyricsActiveIdx: -2,
  };

  try {
    state.lyricsFollow = window.localStorage.getItem("aswain_lyrics_follow") !== "0";
  } catch (_) {}

  const t = (key) => (I18N[state.lang] && I18N[state.lang][key]) || I18N.ru[key] || key;

  function renderDjView(root) {
    if (root) {
      root.innerHTML = `<div class="main-inner"><p class="panel-empty-hint">${escapeHtml(t("djMixerTitle"))}</p></div>`;
    }
  }

  function renderDjCrateListOnly() {}
  function pushDjDeckMixer() {}
  function syncDjDynamicDom() {}
  function ensureDjRafLoop() {}

  function isArtistFollowed(artistId) {
    return artistId > 0 && state.followedArtists.has(artistId);
  }

  function isTrackReposted(tr) {
    return Boolean(tr && (tr.reposted || state.repostedTracks.has(tr.id)));
  }

  function send(action, payload = {}) {
    if (window.chrome && window.chrome.webview) {
      window.chrome.webview.postMessage({ action, payload });
    }
  }

  function syncLikePendingInDom(trackId, pending) {
    document.querySelectorAll(`.track-row [data-act="like"][data-track-id="${trackId}"]`).forEach((btn) => {
      btn.classList.toggle("is-pending", Boolean(pending));
    });
    const nowLike = document.getElementById("btnNowLike");
    if (nowLike && state.nowPlaying && state.nowPlaying.id === trackId) {
      nowLike.classList.toggle("is-pending", Boolean(pending));
    }
    const pLike = document.getElementById("btnPlayerLike");
    if (pLike && state.nowPlaying && state.nowPlaying.id === trackId) {
      pLike.classList.toggle("is-pending", Boolean(pending));
    }
  }

  const likePendingPrev = new Map();

  function applyLikeVisual(btn, liked) {
    if (!btn) return;
    btn.classList.toggle("active", Boolean(liked));
    if (btn.dataset) btn.dataset.liked = liked ? "1" : "0";
    const svg = btn.querySelector("svg");
    if (svg) svg.setAttribute("fill", liked ? "currentColor" : "none");
  }

  function settlePendingLike(trackId, prevLiked, revert) {
    state.pendingLikes.delete(trackId);
    syncLikePendingInDom(trackId, false);
    likePendingPrev.delete(trackId);
    if (!revert || typeof prevLiked !== "boolean") return;
    updateAllTrackArrays(trackId, (tr) => {
      tr.liked = prevLiked;
    });
    syncLikeStateInDom(trackId, prevLiked);
    if (state.view === "likes") renderMain();
  }

  function requestToggleLike(trackId, like) {
    const id = Number(trackId);
    const nextLiked = Boolean(like);
    if (!id || state.pendingLikes.has(id)) {
      return;
    }
    const prevLiked = trackIdLikedState(id);
    state.pendingLikes.add(id);
    likePendingPrev.set(id, prevLiked);
    // Optimistic UI: flip every heart immediately; the backend event confirms or rolls back.
    updateAllTrackArrays(id, (tr) => {
      tr.liked = nextLiked;
    });
    syncLikeStateInDom(id, nextLiked);
    syncLikePendingInDom(id, true);
    send("toggleLike", { trackId: id, like: nextLiked });
    setTimeout(() => {
      if (state.pendingLikes.has(id)) {
        settlePendingLike(id, likePendingPrev.get(id), true);
      }
    }, 15000);
  }

  function trackIdLikedState(trackId) {
    let liked = Boolean(state.nowPlaying && state.nowPlaying.id === trackId && state.nowPlaying.liked);
    updateAllTrackArrays(trackId, (tr) => {
      liked = Boolean(tr.liked);
    });
    return liked;
  }

  function formatTrackCount(n) {
    const num = Number(n) || 0;
    if (state.lang !== "ru") {
      return `${num} ${num === 1 ? "track" : "tracks"}`;
    }
    const mod100 = num % 100;
    const mod10 = num % 10;
    let word = "треков";
    if (mod100 < 11 || mod100 > 14) {
      if (mod10 === 1) word = "трек";
      else if (mod10 >= 2 && mod10 <= 4) word = "трека";
    }
    return `${num} ${word}`;
  }

  function formatTime(sec) {
    if (!Number.isFinite(sec) || sec < 0) sec = 0;
    const total = Math.floor(sec);
    const hrs = Math.floor(total / 3600);
    const mins = Math.floor((total % 3600) / 60);
    const secs = total % 60;
    if (hrs > 0) {
      return `${hrs}:${String(mins).padStart(2, "0")}:${String(secs).padStart(2, "0")}`;
    }
    return `${mins}:${String(secs).padStart(2, "0")}`;
  }

  function formatNumber(n) {
    if (!n) return "0";
    return new Intl.NumberFormat(state.lang === "ru" ? "ru-RU" : "en-US").format(n);
  }

  function formatCompactNumber(n) {
    const val = Math.max(0, Number(n) || 0);
    if (val < 1000) return String(Math.round(val));
    if (val < 1000000) {
      const k = val / 1000;
      return `${(k >= 100 ? k.toFixed(0) : k.toFixed(1)).replace(/\.0$/, "")}K`;
    }
    const m = val / 1000000;
    return `${(m >= 100 ? m.toFixed(0) : m.toFixed(1)).replace(/\.0$/, "")}M`;
  }

  const STAT_PLAY_SVG = `<svg width="10" height="10" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true"><polygon points="6 4 20 12 6 20 6 4"/></svg>`;
  const STAT_HEART_SVG = `<svg width="10" height="10" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true"><path d="M20.84 4.61a5.5 5.5 0 0 0-7.78 0L12 5.67l-1.06-1.06a5.5 5.5 0 0 0-7.78 7.78l1.06 1.06L12 21.23l7.78-7.78 1.06-1.06a5.5 5.5 0 0 0 0-7.78z"/></svg>`;
  const dislikeHeartSvg = (size = 15) =>
    `<svg width="${size}" height="${size}" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><path d="M20.84 4.61a5.5 5.5 0 0 0-7.78 0L12 5.67l-1.06-1.06a5.5 5.5 0 0 0-7.78 7.78l1.06 1.06L12 21.23l7.78-7.78 1.06-1.06a5.5 5.5 0 0 0 0-7.78z"/><line x1="3" y1="3" x2="21" y2="21"/></svg>`;

  function formatBytes(bytes) {
    const b = Number(bytes) || 0;
    if (b < 1024) return `${b} B`;
    if (b < 1024 * 1024) return `${(b / 1024).toFixed(0)} KB`;
    return `${(b / (1024 * 1024)).toFixed(1)} MB`;
  }

  function formatDurationVerbose(ms) {
    const totalSec = Math.max(0, Math.floor((Number(ms) || 0) / 1000));
    const hrs = Math.floor(totalSec / 3600);
    const mins = Math.floor((totalSec % 3600) / 60);
    if (state.lang === "ru") {
      return hrs > 0 ? `${hrs} ч ${mins} мин` : `${mins} мин`;
    }
    return hrs > 0 ? `${hrs}h ${mins}m` : `${mins}m`;
  }

  function updateAllTrackArrays(trackId, fn) {
    [
      state.discover.charts,
      state.wave ? state.wave.tracks : null,
      state.stream.tracks,
      state.likes.tracks,
      state.history.tracks,
      state.offline.tracks,
      state.search.tracks,
      state.related.tracks,
      state.queue.tracks,
      state.playlistDetail.data ? state.playlistDetail.data.tracks : null,
      state.artistDetail.tracks,
      state.mixLab ? state.mixLab.candidates : null,
      state.mixLab && state.mixLab.activeMix ? state.mixLab.activeMix.tracks : null,
    ].forEach((list) => {
      if (!list) return;
      list.forEach((tr) => {
        if (!tr || !tr.id) return;
        if (!trackId || tr.id === trackId) fn(tr);
      });
    });
    (state.discover.sections || []).forEach((sec) => {
      (sec && sec.items ? sec.items : []).forEach((tr) => {
        if (!tr || !tr.id) return;
        if (tr.liked === undefined && tr.likedCount === undefined && tr.playbackCount === undefined) return;
        if (!trackId || tr.id === trackId) fn(tr);
      });
    });
    if (state.nowPlaying && (!trackId || state.nowPlaying.id === trackId)) {
      fn(state.nowPlaying);
    }
  }

  function syncRepostStateInDom(trackId, reposted) {
    document.querySelectorAll(`.track-row [data-act="repost"][data-track-id="${trackId}"]`).forEach((btn) => {
      btn.dataset.reposted = reposted ? "1" : "0";
      btn.classList.toggle("active", Boolean(reposted));
    });
    const nowRep = document.getElementById("btnNowRepost");
    if (nowRep && state.nowPlaying && state.nowPlaying.id === trackId) {
      nowRep.classList.toggle("active", Boolean(reposted));
      nowRep.querySelector("span").textContent = reposted ? t("repostedBtn") : t("repostBtn");
    }
  }

  function syncOfflineStateInDom(trackId, offline) {
    document.querySelectorAll(`.track-row [data-act="offline"][data-track-id="${trackId}"]`).forEach((btn) => {
      btn.dataset.offline = offline ? "1" : "0";
      btn.classList.toggle("active", Boolean(offline));
    });
    const nowOff = document.getElementById("btnNowOffline");
    if (nowOff && state.nowPlaying && state.nowPlaying.id === trackId) {
      nowOff.classList.toggle("is-saved", Boolean(offline));
      nowOff.querySelector("span").textContent = offline ? t("offlineSavedBtn") : t("offlineSaveBtn");
    }
  }

  function formatCapturedHotkey(e) {
    const ignoreKeys = new Set(["Control", "Alt", "Shift", "Meta", "OS"]);
    if (ignoreKeys.has(e.key)) return null;
    const mods = [];
    if (e.ctrlKey) mods.push("Ctrl");
    if (e.altKey) mods.push("Alt");
    if (e.shiftKey) mods.push("Shift");
    if (e.metaKey) mods.push("Win");
    if (mods.length === 0 && !/^F([1-9]|1[0-2])$/i.test(e.key)) return null;
    let key = e.key;
    if (key === " ") key = "Space";
    else if (key === "ArrowLeft") key = "Left";
    else if (key === "ArrowRight") key = "Right";
    else if (key === "ArrowUp") key = "Up";
    else if (key === "ArrowDown") key = "Down";
    else if (key.length === 1) key = key.toUpperCase();
    return [...mods, key].join("+");
  }

  function escapeHtml(str) {
    if (!str) return "";
    return String(str)
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  function imgTag(url, cls, eager = false) {
    const smallArt = /track-thumb|queue-item-art|comment-avatar|account-avatar|seed-chip-art|recent-mix-art/.test(cls || "");
    const finalUrl = MOBILE_OPT ? mobileArtUrl(url, smallArt) : url;
    const clean = finalUrl ? escapeHtml(finalUrl) : "";
    const emptyCls = clean ? "" : " is-empty";
    const loadingAttr = eager ? "" : ' loading="lazy"';
    return `<img class="${cls}${emptyCls}" src="${clean}" alt=""${loadingAttr} decoding="async" referrerpolicy="no-referrer" onerror="this.classList.add('is-empty')" />`;
  }

  const PLACEHOLDER_DISC = `<span class="art-placeholder" aria-hidden="true"><svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5"><circle cx="12" cy="12" r="9"/><circle cx="12" cy="12" r="2.5"/></svg></span>`;
  const PLAY_SVG = `<svg width="14" height="14" viewBox="0 0 24 24" fill="currentColor"><polygon points="6 4 20 12 6 20 6 4"/></svg>`;
  const PAUSE_SVG = `<svg width="14" height="14" viewBox="0 0 24 24" fill="currentColor"><rect x="6" y="4" width="4" height="16"/><rect x="14" y="4" width="4" height="16"/></svg>`;
  const PLAYING_BARS_SVG = `<span class="eq-bars" aria-hidden="true"><span></span><span></span><span></span></span>`;
  const CHEV_L = `<svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><polyline points="15 18 9 12 15 6"/></svg>`;
  const CHEV_R = `<svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><polyline points="9 18 15 12 9 6"/></svg>`;
  const LINK_SVG = `<svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><path d="M10 13a5 5 0 0 0 7.54.54l3-3a5 5 0 0 0-7.07-7.07l-1.72 1.71"/><path d="M14 11a5 5 0 0 0-7.54-.54l-3 3a5 5 0 0 0 7.07 7.07l1.71-1.71"/></svg>`;
  const REFRESH_SVG = `<svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><polyline points="23 4 23 10 17 10"/><path d="M20.49 15a9 9 0 1 1-2.12-9.36L23 10"/></svg>`;
  const WAVE_SVG = `<svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><polyline points="2 12 6 12 9 4 14 20 17 12 22 12"/></svg>`;

  function copyTrackLink(track) {
    const url = track && track.permalinkUrl ? String(track.permalinkUrl).trim() : "";
    if (!url) return;
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(url).catch(() => {});
    }
    send("copyText", { text: url, notify: true });
  }

  function parseTagList(raw) {
    if (!raw) return [];
    const tags = [];
    const re = /"([^"]+)"|(\S+)/g;
    let m;
    while ((m = re.exec(String(raw))) !== null && tags.length < 12) {
      const val = (m[1] || m[2] || "").trim();
      if (val) tags.push(val);
    }
    return tags;
  }

  function formatShortDate(iso) {
    if (!iso) return "";
    const d = new Date(iso);
    if (Number.isNaN(d.getTime())) return "";
    return new Intl.DateTimeFormat(state.lang === "ru" ? "ru-RU" : "en-US", {
      year: "numeric",
      month: "short",
      day: "numeric",
    }).format(d);
  }

  function formatRichTextHtml(raw) {
    if (!raw) return "";
    const urlRe = /(https?:\/\/[^\s<>"']+)/g;
    let out = "";
    let last = 0;
    let m;
    while ((m = urlRe.exec(raw)) !== null) {
      out += escapeHtml(raw.slice(last, m.index));
      const url = m[1];
      out += `<button class="now-desc-link" type="button" data-ext-url="${escapeHtml(url)}">${escapeHtml(url)}</button>`;
      last = m.index + url.length;
    }
    out += escapeHtml(raw.slice(last));
    return out;
  }

  function isTrackStationPlaylist(pl) {
    if (!pl) return false;
    return pl.trackingFeatureName === "personalized-tracks" || /^Related tracks:\s*/i.test(pl.title || "");
  }

  function cleanPlaylistTitle(pl) {
    if (!pl) return "";
    if (pl.trackingFeatureName === "personalized-tracks" && pl.shortTitle) {
      return pl.shortTitle;
    }
    if (/^Related tracks:\s*/i.test(pl.title || "")) {
      return pl.title.replace(/^Related tracks:\s*/i, "");
    }
    return pl.title || "";
  }

  function playlistKey(pl) {
    if (!pl) return "";
    if (pl.urn) return String(pl.urn);
    if (pl.id > 0) return `id:${pl.id}`;
    return `title:${cleanPlaylistTitle(pl)}`;
  }

  function playlistDataAttrs(pl) {
    if (!pl) return "";
    return `data-pl-key="${escapeHtml(playlistKey(pl))}" data-pl-urn="${escapeHtml(pl.urn || "")}" data-pl-id="${Number(pl.id || 0)}" data-pl-title="${escapeHtml(cleanPlaylistTitle(pl))}"`;
  }

  function playlistSubtitle(pl, compact = false) {
    if (!pl) return "";
    let kindLabel = t("playlistLabel");
    if (pl.trackingFeatureName === "your-moods") kindLabel = compact ? t("mixLabel") : t("personalMixLabel");
    else if (pl.trackingFeatureName === "personalized-tracks") kindLabel = t("stationMixLabel");
    else if (pl.trackingFeatureName === "artist-stations") kindLabel = t("artistStationLabel");
    else if (pl.trackingFeatureName === "liked-by") kindLabel = t("pickerLabel");
    else if (pl.isMix) kindLabel = t("mixLabel");
    else if (pl.isAlbum) kindLabel = t("albumLabel");
    else if (pl.creatorName) kindLabel = pl.creatorName;

    if (pl.trackCount > 0) {
      return `${kindLabel} · ${formatTrackCount(pl.trackCount)}`;
    }
    return kindLabel;
  }

  function isPlaylistIdentityActive(urn, id, title) {
    const ctx = state.playbackContext;
    if (!ctx || !state.nowPlaying) return false;
    if (ctx.urn && urn && ctx.urn === urn) return true;
    if (ctx.id > 0 && id > 0 && ctx.id === id) return true;
    if (ctx.title && title && ctx.title === title) return true;
    return false;
  }

  function isActivePlaylistContext(pl) {
    if (!pl) return false;
    return isPlaylistIdentityActive(pl.urn || "", Number(pl.id || 0), cleanPlaylistTitle(pl))
      || (pl.title ? isPlaylistIdentityActive("", 0, pl.title) : false);
  }

  function isAudioActivelyPlaying() {
    return state.progress.state === "playing" || state.progress.state === "buffering";
  }

  function recordMixOptimistic(pl) {
    if (!pl || !pl.title || isTrackStationPlaylist(pl)) return;
    if (pl.urn && pl.urn.startsWith("local:custom_mix:")) return;
    if (pl.kind === "station" || pl.kind === "history" || pl.kind === "chart" || pl.kind === "artist") return;
    const key = pl.urn || (pl.id > 0 ? String(pl.id) : pl.title);
    state.recentMixes.mixes = [
      pl,
      ...(state.recentMixes.mixes || []).filter((m) => (m.urn || (m.id > 0 ? String(m.id) : m.title)) !== key),
    ].slice(0, 20);
  }

  function buildPlaylistContextPayload(pl) {
    if (!pl) return null;
    return {
      kind: pl.isMix ? "mix" : (pl.isAlbum ? "album" : "playlist"),
      id: pl.id || 0,
      urn: pl.urn || "",
      title: cleanPlaylistTitle(pl),
      permalinkUrl: pl.permalinkUrl || "",
      artworkUrl: pl.artworkUrl || "",
      description: pl.description || "",
      creatorName: pl.creatorName || "",
      trackingFeatureName: pl.trackingFeatureName || "",
      trackCount: pl.trackCount || (pl.tracks ? pl.tracks.length : 0),
    };
  }

  function fallbackWaveform(trackId) {
    const bars = [];
    let seed = Math.abs(Number(trackId) || 17) % 9973 + 1;
    for (let i = 0; i < 120; i++) {
      seed = (seed * 16807) % 2147483647;
      bars.push(Math.min(0.95, 0.22 + ((seed % 70) / 100)));
    }
    return bars;
  }

  function updateWindowControlsUi() {
    const maxEl = document.getElementById("iconWinMax");
    const resEl = document.getElementById("iconWinRestore");
    if (maxEl && resEl) {
      maxEl.classList.toggle("hidden", state.windowMaximized);
      resEl.classList.toggle("hidden", !state.windowMaximized);
    }
  }

  function reportUiContextNow() {
    let title = "";
    if (state.view === "playlist" && state.playlistDetail.data) {
      title = cleanPlaylistTitle(state.playlistDetail.data);
    } else if (state.view === "artist" && state.artistDetail.user) {
      title = state.artistDetail.user.username || "";
    } else if (state.view === "now" && state.nowPlaying) {
      title = state.nowPlaying.title || "";
    }
    send("reportUiContext", {
      view: state.view,
      title,
      query: state.view === "search" ? state.search.query : "",
    });
  }

  function applyStaticI18n() {
    document.documentElement.lang = state.lang;
    document.querySelectorAll("[data-i18n]").forEach((el) => {
      el.textContent = t(el.dataset.i18n);
    });
    document.querySelectorAll("[data-i18n-placeholder]").forEach((el) => {
      el.placeholder = t(el.dataset.i18nPlaceholder);
    });
    document.querySelectorAll("[data-i18n-title]").forEach((el) => {
      el.title = t(el.dataset.i18nTitle);
    });
  }

  let routeAnimTimer = 0;

  function applyRoute(route, pushHistory = true, fromPopState = false) {
    if (route && route.view === "about") {
      route = { view: "discover" };
    }
    if (pushHistory) {
      const cur = state.routeStack[state.routeIndex];
      const same = cur && cur.view === route.view && JSON.stringify(cur.param || null) === JSON.stringify(route.param || null);
      if (!same) {
        state.routeStack = state.routeStack.slice(0, state.routeIndex + 1);
        state.routeStack.push(route);
        state.routeIndex = state.routeStack.length - 1;
        if (!fromPopState && window.history && window.history.pushState) {
          window.history.pushState({ idx: state.routeIndex }, "", `#${route.view}`);
        }
      }
    }
    const nextRouteKey = `${route.view}:${route.param ? `${route.param.id || 0}:${route.param.urn || ""}` : ""}`;
    const routeChanged = Boolean(state._routeKey) && state._routeKey !== nextRouteKey;
    state._routeKey = nextRouteKey;
    state.view = route.view;

    const mainViewEl = document.getElementById("mainView");
    if (mainViewEl) {
      clearTimeout(routeAnimTimer);
      if (routeChanged) {
        mainViewEl.classList.remove("view-route-enter");
        void mainViewEl.offsetWidth;
        mainViewEl.classList.add("view-route-enter");
        routeAnimTimer = setTimeout(() => mainViewEl.classList.remove("view-route-enter"), 210);
      } else {
        mainViewEl.classList.remove("view-route-enter");
      }
    }

    const inCollectionGroup = ["likes", "library", "history", "offline", "stats"].includes(route.view);
    document.querySelectorAll(".nav-item[data-view]").forEach((btn) => {
      const match = btn.id === "navCollectionHub" ? inCollectionGroup : (btn.dataset.view === route.view);
      btn.classList.toggle("active", match);
    });

    if (route.view === "discover") {
      if (state.discover.sections.length === 0) {
        state.discover.loading = true;
        send("loadDiscover", { force: false });
      }
    } else if (route.view === "wave") {
      const waveStale = !state.wave.loadedAt || (Date.now() - state.wave.loadedAt) > 45000;
      if (state.wave.tracks.length === 0 || state.tasteDirty || waveStale) {
        const prevIds = (state.wave.tracks || []).map((tr) => tr.id).filter(Boolean);
        state.wave.loading = true;
        state.wave.error = "";
        state.tasteDirty = false;
        send("loadWave", {
          append: false,
          forceRefresh: prevIds.length > 0 || state.wave.loadedAt > 0,
          seedTrackId: state.nowPlaying ? state.nowPlaying.id : 0,
          excludeIds: prevIds,
        });
      }
    } else if (route.view === "stream") {
      if (state.user) {
        const streamStale = !state.stream.loadedAt || (Date.now() - state.stream.loadedAt) > 60000;
        if ((state.stream.tracks.length === 0 && state.stream.playlists.length === 0) || streamStale) {
          if (state.stream.tracks.length === 0 && state.stream.playlists.length === 0) {
            state.stream.loading = true;
          }
          state.stream.error = "";
          send("loadStream", { forceRefresh: streamStale && state.stream.loadedAt > 0 });
        }
      }
    } else if (route.view === "likes" && state.user) {
      if (state.likes.tracks.length === 0) state.likes.loading = true;
      send("loadLikes", {});
    } else if (route.view === "library" && state.user && state.library.playlists.length === 0) {
      state.library.loading = true;
      send("loadLibrary");
    } else if (route.view === "history") {
      if (state.history.tracks.length === 0) state.history.loading = true;
      send("loadHistory");
    } else if (route.view === "offline") {
      state.offline.loading = true;
      send("loadOffline");
    } else if (route.view === "stats") {
      state.stats.loading = true;
      send("loadStats");
    } else if (route.view === "now" && state.nowPlaying) {
      if (state.related.trackId !== state.nowPlaying.id || state.comments.trackId !== state.nowPlaying.id) {
        state.related = { trackId: state.nowPlaying.id, tracks: [], loading: true };
        state.comments = { trackId: state.nowPlaying.id, items: [], nextHref: "", loading: true, error: "" };
        send("loadTrackExtras", { trackId: state.nowPlaying.id });
      }
    } else if (route.view === "playlist" && route.param) {
      if (!route.param.skipFetch) {
        state.playlistDetail = { data: route.param.preview || null, loading: true, error: "" };
        send("loadPlaylist", { id: route.param.id || 0, urn: route.param.urn || "", permalinkUrl: (route.param.preview && route.param.preview.permalinkUrl) || "" });
      }
    } else if (route.view === "artist" && route.param) {
      if (!route.param.skipFetch) {
        state.artistDetail = { user: null, tracks: [], playlists: [], loading: true, error: "" };
        send("loadArtist", { id: route.param.id });
      }
    } else if (route.view === "dj" && state.djMixEnabled) {
      if (!state.dj.active) {
        send("djSetMode", { enabled: true });
      }
      if (state.history.tracks.length === 0 && !state.history.loading) {
        send("loadHistory");
      }
      if (state.user && state.likes.tracks.length === 0 && !state.likes.loading) {
        send("loadLikes", {});
      }
      if (state.wave.tracks.length === 0 && !state.wave.loading) {
        send("loadWave", { append: false, forceRefresh: false });
      }
    }
    updateHistoryNavButtons();
    reportUiContextNow();
    renderMain();
  }

  function updateHistoryNavButtons() {
    const backBtn = document.getElementById("btnNavBack");
    const fwdBtn = document.getElementById("btnNavForward");
    if (backBtn) backBtn.disabled = state.routeIndex <= 0;
    if (fwdBtn) fwdBtn.disabled = state.routeIndex >= state.routeStack.length - 1;
  }

  function navigateTo(view) {
    applyRoute({ view }, true);
  }

  function goBack() {
    if (state.routeIndex > 0) {
      state.routeIndex -= 1;
      applyRoute(state.routeStack[state.routeIndex], false, true);
    }
  }

  function goForward() {
    if (state.routeIndex < state.routeStack.length - 1) {
      state.routeIndex += 1;
      applyRoute(state.routeStack[state.routeIndex], false, true);
    }
  }

  function openPlaylist(pl, skipFetch = false) {
    if (!pl) return;
    applyRoute({ view: "playlist", param: { id: pl.id || 0, urn: pl.urn || "", preview: pl, skipFetch } }, true);
  }

  function openActiveContext() {
    const ctx = state.playbackContext;
    if (!ctx) return;
    if (ctx.urn && ctx.urn.startsWith("local:custom_mix:")) {
      const mid = ctx.urn.slice("local:custom_mix:".length);
      const found = (state.mixLab.savedMixes || []).find((m) => m.id === mid)
        || (state.mixLab.mixHistory || []).find((m) => m.id === mid);
      if (found) {
        state.mixLab.activeMix = found;
        state.mixLab.seeds = [...(found.seeds || [])];
      }
      navigateTo("mixlab");
      return;
    }
    if (ctx.id > 0 || ctx.urn) {
      if (ctx.kind === "station") {
        navigateTo("now");
      } else {
        openPlaylist({ id: ctx.id, urn: ctx.urn, title: ctx.title, permalinkUrl: ctx.permalinkUrl, isMix: ctx.kind === "mix", isAlbum: ctx.kind === "album" });
      }
    }
  }

  function playPlaylistNow(pl) {
    if (!pl) return;
    if (pl.urn && pl.urn.startsWith("local:custom_mix:")) {
      const cid = pl.urn.slice("local:custom_mix:".length);
      send("playCustomMix", { id: cid, startIndex: 0, shuffle: false });
      return;
    }
    if (isActivePlaylistContext(pl)) {
      send("togglePlayPause");
      return;
    }
    recordMixOptimistic(pl);
    send("playPlaylist", { id: pl.id || 0, urn: pl.urn || "", permalinkUrl: pl.permalinkUrl || "" });
  }

  function openArtist(userId, skipFetch = false) {
    if (!userId) return;
    applyRoute({ view: "artist", param: { id: userId, skipFetch } }, true);
  }

  function playTracks(tracks, startIndex = 0, context = null, shuffle = null) {
    if (!tracks || tracks.length === 0) return;
    if (context && (context.kind === "mix" || context.kind === "playlist" || context.kind === "album")) {
      recordMixOptimistic({
        id: context.id || 0,
        urn: context.urn || "",
        title: context.title || "",
        permalinkUrl: context.permalinkUrl || "",
        artworkUrl: context.artworkUrl || "",
        description: context.description || "",
        creatorName: context.creatorName || "",
        trackingFeatureName: context.trackingFeatureName || "",
        trackCount: context.trackCount || tracks.length,
        isMix: context.kind === "mix",
        isAlbum: context.kind === "album",
      });
    }
    const payload = { tracks, startIndex, context };
    if (typeof shuffle === "boolean") payload.shuffle = shuffle;
    send("playList", payload);
  }

  function openTokenModal() {
    document.getElementById("tokenModal").classList.remove("hidden");
    const inp = document.getElementById("tokenInput");
    inp.value = "";
    inp.focus();
  }

  function closeTokenModal() {
    document.getElementById("tokenModal").classList.add("hidden");
  }

  function renderPlaylistModalList() {
    const listEl = document.getElementById("playlistModalList");
    if (!listEl) return;
    const track = state.playlistModalTrack;
    const allPl = state.library.playlists || [];
    const meId = state.user ? state.user.id : 0;
    const ownPl = allPl.filter((pl) => !pl.isMix && (!pl.creatorId || pl.creatorId === meId));
    if (!track) {
      listEl.innerHTML = "";
      listEl.classList.add("hidden");
      return;
    }
    listEl.classList.remove("hidden");
    if (!state.user) {
      listEl.innerHTML = `<p class="modal-desc" style="margin:0">${escapeHtml(t("authNeededLibrary"))}</p>`;
      return;
    }
    if (ownPl.length === 0) {
      listEl.innerHTML = `<p class="modal-desc" style="margin:0">${escapeHtml(t("noOwnPlaylists"))}</p>`;
      return;
    }
    listEl.innerHTML = ownPl
      .map((pl) => `
        <button class="playlist-modal-item" data-pick-pl-id="${pl.id}" type="button">
          <span class="playlist-modal-name">${escapeHtml(cleanPlaylistTitle(pl))}</span>
          <span class="playlist-modal-meta">${escapeHtml(formatTrackCount(pl.trackCount || 0))}</span>
        </button>
      `)
      .join("");
    listEl.querySelectorAll("[data-pick-pl-id]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const plId = Number(btn.dataset.pickPlId);
        if (plId > 0 && state.playlistModalTrack) {
          send("addTrackToPlaylist", { playlistId: plId, trackId: state.playlistModalTrack.id });
          closePlaylistModal();
        }
      });
    });
  }

  function openPlaylistModal(track = null) {
    state.playlistModalTrack = track || null;
    const modal = document.getElementById("playlistModal");
    const titleEl = document.getElementById("playlistModalTitle");
    const trackLabelEl = document.getElementById("playlistModalTrackLabel");
    if (!modal) return;
    titleEl.textContent = track ? t("addToPlaylistTitle") : t("newPlaylistHeading");
    if (track) {
      trackLabelEl.textContent = track.artistName ? `${track.artistName} — ${track.title}` : track.title;
      trackLabelEl.classList.remove("hidden");
    } else {
      trackLabelEl.classList.add("hidden");
    }
    document.getElementById("newPlaylistTitle").value = "";
    if (state.user && (state.library.playlists || []).length === 0) {
      send("loadLibrary");
    }
    renderPlaylistModalList();
    modal.classList.remove("hidden");
    if (!track) {
      document.getElementById("newPlaylistTitle").focus();
    }
  }

  function closePlaylistModal() {
    const modal = document.getElementById("playlistModal");
    if (modal) modal.classList.add("hidden");
    state.playlistModalTrack = null;
  }

  function setPlayGlyph(btn, showPause) {
    if (!btn) return;
    const glyph = showPause ? "pause" : "play";
    if (btn.dataset.glyph !== glyph) {
      btn.dataset.glyph = glyph;
      btn.innerHTML = showPause ? PAUSE_SVG : PLAY_SVG;
    }
    btn.title = showPause ? t("pausePlayback") : t("playAll");
  }

  function syncPlayingStateInDom() {
    const activeId = state.nowPlaying ? state.nowPlaying.id : 0;
    const playingNow = isAudioActivelyPlaying();

    document.querySelectorAll(".track-row").forEach((row) => {
      const isRowActive = activeId > 0 && Number(row.dataset.trackId) === activeId;
      row.classList.toggle("playing", isRowActive);
      row.classList.toggle("is-actively-playing", isRowActive && playingNow);
      row.classList.toggle("is-paused", isRowActive && !playingNow);
    });

    document.querySelectorAll("[data-pl-key]").forEach((el) => {
      const active = isPlaylistIdentityActive(
        el.dataset.plUrn || "",
        Number(el.dataset.plId || 0),
        el.dataset.plTitle || ""
      );
      const showPause = active && playingNow;
      el.classList.toggle("is-playing", active);

      const playBtn = el.querySelector(".js-pl-play");
      if (playBtn) {
        playBtn.classList.toggle("active", active);
        if (el.id === "discoverSpotlight") {
          const span = playBtn.querySelector("span");
          const label = active ? (playingNow ? t("pausePlayback") : t("continuePlayback")) : t("playMix");
          const glyph = showPause ? "pause" : "play";
          if (playBtn.dataset.glyph !== glyph) {
            playBtn.dataset.glyph = glyph;
            playBtn.innerHTML = `${showPause ? PAUSE_SVG : PLAY_SVG}<span>${escapeHtml(label)}</span>`;
          } else if (span) {
            span.textContent = label;
          }
        } else {
          setPlayGlyph(playBtn, showPause);
        }
      }

      if (el.id === "discoverSpotlight") {
        const kicker = el.querySelector(".spotlight-kicker");
        if (kicker) {
          kicker.classList.toggle("is-live", active);
          kicker.textContent = active ? t("playingNowTag") : (el.dataset.plDefaultSub || "");
        }
      } else if (el.id === "playlistDetailHero") {
        const kindEl = el.querySelector(".detail-kind");
        if (kindEl) {
          kindEl.textContent = active ? t("playingNowTag") : (el.dataset.plDefaultKind || "");
        }
        const btnAll = document.getElementById("btnPlayPlAll");
        if (btnAll) {
          btnAll.textContent = active ? (playingNow ? t("pausePlayback") : t("continuePlayback")) : t("playAll");
        }
      }
    });

    const waveBanner = document.getElementById("waveBanner");
    if (waveBanner) {
      const waveActive = Boolean(state.playbackContext && state.playbackContext.kind === "wave");
      waveBanner.classList.toggle("is-playing", waveActive);
      const kickerText = document.getElementById("waveKickerText");
      if (kickerText) {
        kickerText.textContent = waveActive ? t("wavePlayingTag") : t("waveKicker");
      }
        const btnWave = document.getElementById("btnStartWave");
      if (btnWave) {
        const showPause = waveActive && playingNow;
        const label = waveActive ? (playingNow ? t("pausePlayback") : t("continuePlayback")) : t("startWaveBtn");
        btnWave.innerHTML = `${showPause ? PAUSE_SVG : PLAY_SVG}<span>${escapeHtml(label)}</span>`;
      }
    }
    updateTopWaveBtn();
  }

  function syncLikeStateInDom(trackId, liked) {
    document.querySelectorAll(`.track-row [data-act="like"][data-track-id="${trackId}"]`).forEach((btn) => {
      btn.dataset.liked = liked ? "1" : "0";
      applyLikeVisual(btn, liked);
    });
    if (state.nowPlaying && state.nowPlaying.id === trackId) {
      const nowLike = document.getElementById("btnNowLike");
      if (nowLike) {
        nowLike.classList.toggle("active", Boolean(liked));
        nowLike.textContent = liked ? t("liked") : t("like");
      }
      applyLikeVisual(document.getElementById("btnPlayerLike"), liked);
    }
  }

  function syncAllLikedHeartsInDom(idSet) {
    if (!idSet) return;
    document.querySelectorAll('.track-row [data-act="like"]').forEach((btn) => {
      const tid = Number(btn.dataset.trackId);
      const liked = idSet.has(tid);
      btn.dataset.liked = liked ? "1" : "0";
      applyLikeVisual(btn, liked);
    });
    if (state.nowPlaying) {
      const nowLike = document.getElementById("btnNowLike");
      if (nowLike) {
        const liked = Boolean(state.nowPlaying.liked);
        nowLike.classList.toggle("active", liked);
        nowLike.textContent = liked ? t("liked") : t("like");
      }
      applyLikeVisual(document.getElementById("btnPlayerLike"), Boolean(state.nowPlaying.liked));
    }
  }

  const EQ_BAND_LABELS = ["31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"];
  const EQ_PRESET_CURVES = {
    default: [0, 0, 0, 0, 0, 0, 0, 0, 0, 0],
    voice: [-6, -4, -1.5, 0.5, 1.5, 3, 5.5, 4, 2.5, 1.5],
    bass: [7.5, 8.5, 4.5, 1, 0, 0, 0, 0.5, 1, 1.5],
    club: [5.5, 7.5, 4, 0, -1, 0, 1.5, 3, 4, 4],
  };

  function getDspChainSummary() {
    const s = state.settings;
    const preset = s.eqPreset || "default";
    const pct = s.boostPercent ?? 100;
    const speed = Number(s.playbackSpeed ?? 1.0);
    const rev = s.reverbPercent ?? 0;
    const norm = Boolean(s.normalizeVolume);
    const cf = s.crossfadeSeconds ?? 0;

    const parts = [];
    const presetLabel = preset === "bass" ? "Bass" : preset === "voice" ? "Voice" : preset === "club" ? "Club" : preset === "custom" ? "Custom" : "Flat";
    if (preset !== "default") parts.push(presetLabel);
    if (Math.abs(speed - 1.0) >= 0.005) parts.push(`${speed.toFixed(2)}x`);
    if (rev > 0) parts.push(`Rev ${rev}%`);
    if (pct !== 100 || parts.length === 0) parts.push(`${pct}%`);
    if (norm) parts.push("Auto");
    if (cf > 0) parts.push(`CF ${cf}s`);
    return parts.join(" · ");
  }

  function isDspModified() {
    const s = state.settings;
    const speed = Number(s.playbackSpeed ?? 1.0);
    return (
      (s.boostPercent ?? 100) !== 100 ||
      (s.eqPreset || "default") !== "default" ||
      Math.abs(speed - 1.0) >= 0.005 ||
      (s.reverbPercent ?? 0) > 0 ||
      Boolean(s.normalizeVolume) ||
      (s.crossfadeSeconds ?? 0) > 0
    );
  }

  function updateEqRackDom() {
    const bands = Array.isArray(state.settings.eqBands) && state.settings.eqBands.length === 10
      ? state.settings.eqBands
      : EQ_PRESET_CURVES.default;
    for (let i = 0; i < 10; i++) {
      const db = Math.max(-12, Math.min(12, Number(bands[i] || 0)));
      const valEl = document.querySelector(`[data-eq-val="${i}"]`);
      const fillEl = document.querySelector(`[data-eq-fill="${i}"]`);
      const thumbEl = document.querySelector(`[data-eq-thumb="${i}"]`);
      const railEl = document.querySelector(`[data-eq-rail="${i}"]`);
      if (!valEl || !fillEl || !thumbEl || !railEl) continue;

      const rounded = Math.round(db * 2) / 2;
      const text = rounded > 0 ? `+${Number.isInteger(rounded) ? rounded : rounded.toFixed(1)}` : (rounded < 0 ? `${Number.isInteger(rounded) ? rounded : rounded.toFixed(1)}` : "0");
      valEl.textContent = text;
      const nonZero = Math.abs(db) >= 0.2;
      valEl.classList.toggle("nonzero", nonZero);
      thumbEl.classList.toggle("active", nonZero);

      const pctPos = ((db + 12) / 24) * 100;
      thumbEl.style.bottom = `${pctPos}%`;
      if (db >= 0) {
        fillEl.classList.remove("cut");
        fillEl.style.top = "";
        fillEl.style.bottom = "50%";
        fillEl.style.height = `${(db / 12) * 50}%`;
      } else {
        fillEl.classList.add("cut");
        fillEl.style.bottom = "";
        fillEl.style.top = "50%";
        fillEl.style.height = `${(-db / 12) * 50}%`;
      }
      railEl.setAttribute("aria-valuenow", String(rounded));
    }
  }

  function setRangePct(el) {
    if (!el) return;
    const min = Number(el.min || 0);
    const max = Number(el.max || 100);
    const val = Number(el.value || 0);
    const pct = max > min ? Math.min(100, Math.max(0, ((val - min) / (max - min)) * 100)) : 0;
    el.style.setProperty("--slider-pct", `${pct.toFixed(1)}%`);
  }

  function updateSidebarCounts() {}

  document.addEventListener("visibilitychange", () => {
    const hidden = Boolean(document.hidden);
    document.documentElement.dataset.winHidden = hidden ? "1" : "0";
    if (!hidden && state.view === "now") {
      scheduleSpectrumDraw();
    }
  });

  function renderCollectionTabsHtml(activeView) {
    const tabs = [
      ["likes", t("likes")],
      ["library", t("library")],
      ["history", t("history")],
      ["offline", t("offlineNav")],
      ["stats", t("statsNav")],
    ];
    return `
      <div class="collection-subtabs" role="tablist" aria-label="${escapeHtml(t("navCollection"))}">
        ${tabs.map(([v, label]) => `<button class="collection-subtab ${activeView === v ? "active" : ""}" data-col-tab="${v}" type="button" role="tab" aria-selected="${activeView === v ? "true" : "false"}">${escapeHtml(label)}</button>`).join("")}
      </div>`;
  }

  function bindCollectionTabEvents(root) {
    if (!root) return;
    root.querySelectorAll("[data-col-tab]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const v = btn.dataset.colTab;
        if (v && v !== state.view) navigateTo(v);
      });
    });
  }

  function updateTopWaveBtn() {
    const waveActive = Boolean(state.playbackContext && state.playbackContext.kind === "wave");
    const navDot = document.getElementById("navWaveLiveDot");
    if (navDot) {
      navDot.classList.toggle("hidden", !waveActive);
    }
  }

  function updateDspUi() {
    const pct = state.settings.boostPercent ?? 100;
    const preset = state.settings.eqPreset || "default";
    const speed = Number(state.settings.playbackSpeed ?? 1.0);
    const rev = state.settings.reverbPercent ?? 0;
    const norm = Boolean(state.settings.normalizeVolume);
    const cf = state.settings.crossfadeSeconds ?? 0;
    const modified = isDspModified();
    const summary = getDspChainSummary();

    const btn = document.getElementById("btnDsp");
    btn.classList.toggle("active", modified);

    const presetShort = preset === "bass" ? "Bass" : preset === "voice" ? "Voice" : preset === "club" ? "Club" : preset === "custom" ? "EQ" : "";
    let badgeText = `${pct}%`;
    if (Math.abs(speed - 1.0) >= 0.005) {
      badgeText = `${speed.toFixed(2)}x` + (rev > 0 ? ` · ${rev}%` : "");
    } else if (presetShort) {
      badgeText = pct !== 100 ? `${presetShort} · ${pct}%` : presetShort;
    } else if (rev > 0) {
      badgeText = `Rev ${rev}%`;
    }
    document.getElementById("dspBadgeText").textContent = badgeText;
    document.getElementById("dspChainSummary").textContent = summary;

    const boostValEl = document.getElementById("dspBoostValue");
    boostValEl.textContent = `${pct}%`;
    boostValEl.classList.toggle("modified", pct !== 100);
    const boostSlider = document.getElementById("dspBoostSlider");
    boostSlider.value = String(pct);
    setRangePct(boostSlider);

    const revValEl = document.getElementById("dspReverbValue");
    revValEl.textContent = `${rev}%`;
    revValEl.classList.toggle("modified", rev > 0);
    const revSlider = document.getElementById("dspReverbSlider");
    revSlider.value = String(rev);
    setRangePct(revSlider);

    const speedValEl = document.getElementById("dspSpeedValue");
    speedValEl.textContent = `${speed.toFixed(2)}x`;
    speedValEl.classList.toggle("modified", Math.abs(speed - 1.0) >= 0.005);
    const speedSlider = document.getElementById("dspSpeedSlider");
    speedSlider.value = String(Math.round(speed * 100));
    setRangePct(speedSlider);

    const keepPitch = state.settings.preservePitch !== false;
    const pitchChk = document.getElementById("dspPitchLockChk");
    if (pitchChk) pitchChk.checked = keepPitch;

    document.getElementById("btnSpeedSlowed").classList.toggle("active", Math.abs(speed - 0.85) < 0.015 && !keepPitch);
    document.getElementById("btnSpeedNormal").classList.toggle("active", Math.abs(speed - 1.0) < 0.015);
    document.getElementById("btnSpeedNightcore").classList.toggle("active", Math.abs(speed - 1.18) < 0.025 && !keepPitch);
    const btn125 = document.getElementById("btnSpeed125");
    if (btn125) btn125.classList.toggle("active", Math.abs(speed - 1.25) < 0.015 && keepPitch);
    const btn150 = document.getElementById("btnSpeed150");
    if (btn150) btn150.classList.toggle("active", Math.abs(speed - 1.50) < 0.015 && keepPitch);

    const cfValEl = document.getElementById("dspCrossfadeValue");
    cfValEl.textContent = cf > 0 ? `${cf}${t("crossfadeSec")}` : t("crossfadeOff");
    cfValEl.classList.toggle("modified", cf > 0);
    const cfSlider = document.getElementById("dspCrossfadeSlider");
    cfSlider.value = String(cf);
    setRangePct(cfSlider);

    document.getElementById("dspNormalizeChk").checked = norm;

    document.querySelectorAll(".dsp-preset-btn").forEach((b) => {
      b.classList.toggle("active", b.dataset.preset === preset);
    });
    updateEqRackDom();

    const nowChain = document.getElementById("nowSpectrumChainBtn");
    if (nowChain) {
      const chainTitle = summary ? `${t("dspTitle")} · ${summary}` : t("dspTitle");
      nowChain.title = chainTitle;
      nowChain.setAttribute("aria-label", chainTitle);
      nowChain.classList.toggle("active", modified);
    }
    const settingsDspBtn = document.getElementById("btnOpenDspFromSettings");
    if (settingsDspBtn) {
      settingsDspBtn.textContent = summary;
    }
  }

  function renderTrackSkeletons(count = 7) {
    return `<div class="skeleton-track-list">${Array.from({ length: count }, (_, i) => `
      <div class="skeleton-track-row">
        <span class="sk-num">${i + 1}</span>
        <span class="sk-art"></span>
        <span class="sk-meta">
          <span class="sk-line sk-w1"></span>
          <span class="sk-line sk-w2"></span>
        </span>
        <span class="sk-dur"></span>
      </div>`).join("")}</div>`;
  }

  function renderAccountBox() {
    const box = document.getElementById("accountBox");
    if (!box) return;
    if (state.user) {
      const initials = escapeHtml((state.user.username || "SC").slice(0, 2).toUpperCase());
      const subTxt = t("account");
      box.innerHTML = `
        <div class="account-pill">
          <button class="account-profile-btn" id="btnMyProfile" type="button" title="${escapeHtml(state.user.username)}">
            <div class="account-avatar-wrap">
              <span>${initials}</span>
              ${imgTag(state.user.avatarUrl, "account-avatar")}
            </div>
            <div class="account-info">
              <span class="account-name">${escapeHtml(state.user.username || "SoundCloud")}</span>
              <span class="account-sub">${escapeHtml(subTxt)}</span>
            </div>
          </button>
          <button class="icon-btn account-signout-btn" id="btnSignOut" type="button" title="${escapeHtml(t("signOut"))}">
            <svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><path d="M9 21H5a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h4"/><polyline points="16 17 21 12 16 7"/><line x1="21" y1="12" x2="9" y2="12"/></svg>
          </button>
        </div>
      `;
      document.getElementById("btnMyProfile").addEventListener("click", () => openArtist(state.user.id));
      document.getElementById("btnSignOut").addEventListener("click", () => send("signOut"));
    } else {
      box.innerHTML = `
        <div class="account-guest-inline">
          <button class="dock-auth-btn" id="btnSignIn" type="button" title="${escapeHtml(t("signInShort"))}" ${state.authModalOpen ? "disabled" : ""}>
            <svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round"><path d="M20 21v-2a4 4 0 0 0-4-4H8a4 4 0 0 0-4 4v2"/><circle cx="12" cy="7" r="4"/></svg>
            <span class="sidebar-signin-label">${escapeHtml(t("signIn"))}</span>
          </button>
          <button class="dock-token-btn" id="btnSignInToken" type="button" title="${escapeHtml(t("tokenShort"))}">
            <svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><path d="M21 2l-2 2m-7.61 7.61a5.5 5.5 0 1 1-7.778 7.778 5.5 5.5 0 0 1 7.777-7.777zm0 0L15.5 7.5m0 0l3 3L22 7l-3-3m-3.5 3.5L19 4"/></svg>
          </button>
        </div>
      `;
      document.getElementById("btnSignIn").addEventListener("click", () => send("signIn"));
      document.getElementById("btnSignInToken").addEventListener("click", openTokenModal);
    }
  }

  function renderPlaylistCardsMarkup(playlists, layoutClass = "card-grid") {
    const playingNow = isAudioActivelyPlaying();
    return `
      <div class="${layoutClass}">
        ${playlists
          .map((pl, idx) => {
            const active = isActivePlaylistContext(pl);
            const showPause = active && playingNow;
            const title = cleanPlaylistTitle(pl);
            const sub = playlistSubtitle(pl, true);
            return `
              <div class="media-card ${active ? "is-playing" : ""}" ${playlistDataAttrs(pl)} data-pl-idx="${idx}" role="button" tabindex="0">
                <div class="card-art-wrap">
                  ${PLACEHOLDER_DISC}
                  ${imgTag(pl.artworkUrl, "card-art")}
                  <button class="card-play-btn js-pl-play ${active ? "active" : ""}" data-glyph="${showPause ? "pause" : "play"}" data-play-pl-idx="${idx}" type="button" title="${escapeHtml(showPause ? t("pausePlayback") : t("playAll"))}">
                    ${showPause ? PAUSE_SVG : PLAY_SVG}
                  </button>
                </div>
                <div class="card-title-row">
                  <span class="card-live-dot" aria-hidden="true"></span>
                  <div class="card-title">${escapeHtml(title)}</div>
                </div>
                <div class="card-sub">${escapeHtml(sub)}</div>
              </div>
            `;
          })
          .join("")}
      </div>
    `;
  }

  function bindPlaylistGridEvents(containerEl, playlists) {
    if (!containerEl) return;
    containerEl.querySelectorAll(".card-play-btn, .feature-play-btn, .recent-mix-play").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        playPlaylistNow(playlists[Number(btn.dataset.playPlIdx)]);
      });
    });
    containerEl.querySelectorAll("[data-pl-idx]").forEach((card) => {
      const openFn = () => openPlaylist(playlists[Number(card.dataset.plIdx)]);
      card.addEventListener("click", (e) => {
        if (e.target.closest("button")) return;
        openFn();
      });
      card.addEventListener("keydown", (e) => {
        if (e.key === "Enter" || e.key === " ") {
          e.preventDefault();
          openFn();
        }
      });
    });
  }

  function renderTrackList(tracks, listId, compact = false, opts = {}) {
    if (!tracks || tracks.length === 0) {
      return "";
    }
    const activeId = state.nowPlaying ? state.nowPlaying.id : 0;
    const removablePlId = Number(opts.removablePlaylistId || opts.ownPlaylistId || 0);
    const showExport = Boolean(opts.showExport);
    const showDislike = Boolean(opts.showDislike);
    const playingNow = isAudioActivelyPlaying();
    return `
      <div class="track-list" id="${listId}">
        ${tracks
          .map((tr, i) => {
            const isPlaying = activeId === tr.id;
            const rowStateClass = isPlaying ? (playingNow ? "playing is-actively-playing" : "playing is-paused") : "";
            const rowContext = tr.repostedBy
              ? `${t("repostBy")} ${tr.repostedBy}`
              : (tr.offlineFormat ? `${tr.offlineFormat.toUpperCase()} · ${formatBytes(tr.offlineSizeBytes)}` : tr.genre || "");
            return `
              <div class="track-row ${compact ? "compact" : ""} ${rowStateClass}" data-track-idx="${i}" data-track-id="${tr.id}">
                <div class="track-index-cell">
                  <span class="track-index">${i + 1}</span>
                  <span class="track-play-glyph" aria-hidden="true">${PLAY_SVG}</span>
                  <span class="track-pause-glyph" aria-hidden="true">${PAUSE_SVG}</span>
                  <span class="track-bars-glyph" aria-hidden="true">${PLAYING_BARS_SVG}</span>
                </div>
                <div class="track-thumb-wrap">
                  ${PLACEHOLDER_DISC}
                  ${imgTag(tr.artworkUrl, "track-thumb")}
                </div>
                <div class="track-main">
                  <div class="track-name">${escapeHtml(tr.title)}</div>
                  <div class="track-subline">
                    <button class="track-artist-btn" data-artist-id="${tr.artistId}" type="button">${escapeHtml(tr.artistName)}</button>
                    <span class="track-inline-stats" title="${escapeHtml(`${formatNumber(tr.playbackCount)} ${t("playsWord")} · ${formatNumber(tr.likesCount)} ${t("likes").toLowerCase()}`)}">
                      <span class="track-stat-chip">${STAT_PLAY_SVG}<span>${formatCompactNumber(tr.playbackCount)}</span></span>
                      <span class="track-stat-chip">${STAT_HEART_SVG}<span>${formatCompactNumber(tr.likesCount)}</span></span>
                    </span>
                  </div>
                </div>
                <div class="track-context">${escapeHtml(rowContext)}</div>
                <div class="track-actions">
                  <button class="icon-btn ${tr.liked ? "active" : ""} ${state.pendingLikes.has(tr.id) ? "is-pending" : ""}" data-act="like" data-track-id="${tr.id}" data-liked="${tr.liked ? "1" : "0"}" type="button" title="${escapeHtml(t("like"))}">
                    <svg width="15" height="15" viewBox="0 0 24 24" fill="${tr.liked ? "currentColor" : "none"}" stroke="currentColor" stroke-width="1.5"><path d="M20.84 4.61a5.5 5.5 0 0 0-7.78 0L12 5.67l-1.06-1.06a5.5 5.5 0 0 0-7.78 7.78l1.06 1.06L12 21.23l7.78-7.78 1.06-1.06a5.5 5.5 0 0 0 0-7.78z"/></svg>
                  </button>
                  <button class="icon-btn btn-dislike ${state.dislikedTracks.has(tr.id) ? "active" : ""}" data-act="dislike" data-track-id="${tr.id}" type="button" title="${escapeHtml(t("dislikeTrack"))}">
                    ${dislikeHeartSvg(15)}
                  </button>
                  ${compact ? "" : `
                  <button class="icon-btn ${isTrackReposted(tr) ? "active" : ""}" data-act="repost" data-track-id="${tr.id}" data-reposted="${isTrackReposted(tr) ? "1" : "0"}" type="button" title="${escapeHtml(t("repostBtn"))}">
                    <svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><polyline points="17 1 21 5 17 9"/><path d="M3 11V9a4 4 0 0 1 4-4h14"/><polyline points="7 23 3 19 7 15"/><path d="M21 13v2a4 4 0 0 1-4 4H3"/></svg>
                  </button>
                  `}
                  ${state.user ? `
                  <button class="icon-btn" data-act="playlist" data-track-idx="${i}" type="button" title="${escapeHtml(t("addToPlaylist"))}">
                    <svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round"><line x1="8" y1="6" x2="21" y2="6"/><line x1="8" y1="12" x2="15" y2="12"/><line x1="8" y1="18" x2="13" y2="18"/><line x1="18" y1="15" x2="18" y2="21"/><line x1="15" y1="18" x2="21" y2="18"/><line x1="3" y1="6" x2="3.01" y2="6"/><line x1="3" y1="12" x2="3.01" y2="12"/><line x1="3" y1="18" x2="3.01" y2="18"/></svg>
                  </button>
                  ` : ""}
                  <button class="icon-btn ${tr.offlineCached ? "active" : ""}" data-act="offline" data-track-id="${tr.id}" data-offline="${tr.offlineCached ? "1" : "0"}" type="button" title="${escapeHtml(tr.offlineCached ? t("removeOfflineBtn") : t("offlineSaveBtn"))}">
                    <svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><polyline points="7 10 12 15 17 10"/><line x1="12" y1="15" x2="12" y2="3"/></svg>
                  </button>
                  ${showExport ? `
                  <button class="icon-btn" data-act="export" data-track-id="${tr.id}" type="button" title="${escapeHtml(t("exportBtn"))}">
                    <svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><polyline points="17 8 12 3 7 8"/><line x1="12" y1="3" x2="12" y2="15"/></svg>
                  </button>
                  ` : ""}
                  ${removablePlId > 0 ? `
                  <button class="icon-btn" data-act="removeFromPl" data-track-id="${tr.id}" data-pl-id="${removablePlId}" type="button" title="${escapeHtml(t("removeFromPlBtn"))}">
                    <svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round"><line x1="18" y1="6" x2="6" y2="18"/><line x1="6" y1="6" x2="18" y2="18"/></svg>
                  </button>
                  ` : ""}
                  ${compact ? "" : `
                  <button class="icon-btn" data-act="seedMix" data-track-idx="${i}" type="button" title="${escapeHtml(t("mixLabSeedAction"))}">
                    <svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><circle cx="12" cy="12" r="2"/><path d="M16.24 7.76a6 6 0 0 1 0 8.49m-8.48-.01a6 6 0 0 1 0-8.49"/><path d="M19.07 4.93a10 10 0 0 1 0 14.14m-14.14 0a10 10 0 0 1 0-14.14"/></svg>
                  </button>
                  <button class="icon-btn" data-act="station" data-track-id="${tr.id}" type="button" title="${escapeHtml(t("station"))}">
                    <svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round"><polygon points="5 3 19 12 5 21 5 3"/></svg>
                  </button>
                  ${tr.permalinkUrl ? `<button class="icon-btn" data-act="copy" data-track-idx="${i}" type="button" title="${escapeHtml(t("copyLink"))}">${LINK_SVG}</button>` : ""}
                  <button class="icon-btn" data-act="next" data-track-idx="${i}" type="button" title="${escapeHtml(t("playNext"))}">
                    <svg width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><polyline points="15 14 20 9 15 4"/><path d="M4 20v-7a4 4 0 0 1 4-4h12"/></svg>
                  </button>
                  `}
                </div>
                <span class="track-duration">${formatTime((tr.durationMs || 0) / 1000)}</span>
              </div>
            `;
          })
          .join("")}
      </div>
    `;
  }

  function bindTrackListEvents(containerEl, tracks, context = null, opts = {}) {
    if (!containerEl) return;
    const ownPlaylistId = Number(opts.removablePlaylistId || opts.ownPlaylistId || 0);
    containerEl.querySelectorAll(".track-row").forEach((row) => {
      row.addEventListener("click", (e) => {
        if (e.target.closest("button")) return;
        const clickedId = Number(row.dataset.trackId || 0);
        const activeId = state.nowPlaying ? state.nowPlaying.id : 0;
        if (clickedId > 0 && clickedId === activeId) {
          send("togglePlayPause");
          return;
        }
        playTracks(tracks, Number(row.dataset.trackIdx), context, opts.forceSequential ? false : null);
      });
    });
    containerEl.querySelectorAll(".track-artist-btn").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        openArtist(Number(btn.dataset.artistId));
      });
    });
    containerEl.querySelectorAll('[data-act="like"]').forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        requestToggleLike(Number(btn.dataset.trackId), btn.dataset.liked !== "1");
      });
    });
    containerEl.querySelectorAll('[data-act="dislike"]').forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        const tid = Number(btn.dataset.trackId);
        if (tid > 0) send("dislikeTrack", { trackId: tid, disliked: !state.dislikedTracks.has(tid) });
      });
    });
    containerEl.querySelectorAll('[data-act="repost"]').forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        send("toggleRepost", { trackId: Number(btn.dataset.trackId), repost: btn.dataset.reposted !== "1" });
      });
    });
    containerEl.querySelectorAll('[data-act="playlist"]').forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        const tr = tracks[Number(btn.dataset.trackIdx)];
        if (tr) openPlaylistModal(tr);
      });
    });
    containerEl.querySelectorAll('[data-act="offline"]').forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        const tid = Number(btn.dataset.trackId);
        if (btn.dataset.offline === "1") {
          send("removeOffline", { trackId: tid });
        } else {
          send("saveOffline", { trackId: tid });
        }
      });
    });
    containerEl.querySelectorAll('[data-act="export"]').forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        send("exportTrack", { trackId: Number(btn.dataset.trackId) });
      });
    });
    containerEl.querySelectorAll('[data-act="removeFromPl"]').forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        const plId = Number(btn.dataset.plId || ownPlaylistId);
        send("removeTrackFromPlaylist", {
          playlistId: plId,
          trackId: Number(btn.dataset.trackId),
        });
      });
    });
    containerEl.querySelectorAll('[data-act="seedMix"]').forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        const tr = tracks[Number(btn.dataset.trackIdx)];
        if (tr) startSeedMixFromTrack(tr);
      });
    });
    containerEl.querySelectorAll('[data-act="station"]').forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        send("startStation", { trackId: Number(btn.dataset.trackId) });
      });
    });
    containerEl.querySelectorAll('[data-act="copy"]').forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        copyTrackLink(tracks[Number(btn.dataset.trackIdx)]);
      });
    });
    containerEl.querySelectorAll('[data-act="next"]').forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        const tr = tracks[Number(btn.dataset.trackIdx)];
        if (tr) send("enqueueNext", tr);
      });
    });
    if (ownPlaylistId > 0) {
      containerEl.querySelectorAll('[data-act="removePl"]').forEach((btn) => {
        btn.addEventListener("click", (e) => {
          e.stopPropagation();
          const tid = Number(btn.dataset.trackId);
          if (tid > 0) send("removeTrackFromPlaylist", { playlistId: ownPlaylistId, trackId: tid });
        });
      });
    }
  }

  const EMPTY_ICONS = {
    offline: `<svg width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><polyline points="7 10 12 15 17 10"/><line x1="12" y1="15" x2="12" y2="3"/></svg>`,
    history: `<svg width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"><circle cx="12" cy="12" r="9"/><polyline points="12 7 12 12 15.5 14"/></svg>`,
    search: `<svg width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"><circle cx="11" cy="11" r="7"/><line x1="20" y1="20" x2="16.2" y2="16.2"/></svg>`,
    playlists: `<svg width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"><path d="M9 18V5l12-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="18" cy="16" r="3"/></svg>`,
    stats: `<svg width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"><line x1="18" y1="20" x2="18" y2="10"/><line x1="12" y1="20" x2="12" y2="4"/><line x1="6" y1="20" x2="6" y2="14"/></svg>`,
    now: `<svg width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"><path d="M3 18v-6a9 9 0 0 1 18 0v6"/><path d="M21 19a2 2 0 0 1-2 2h-1a2 2 0 0 1-2-2v-3a2 2 0 0 1 2-2h3zM3 19a2 2 0 0 0 2 2h1a2 2 0 0 0 2-2v-3a2 2 0 0 0-2-2H3z"/></svg>`,
    auth: `<svg width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"><path d="M20 21v-2a4 4 0 0 0-4-4H8a4 4 0 0 0-4 4v2"/><circle cx="12" cy="7" r="4"/></svg>`,
    wave: `<svg width="28" height="28" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"><path d="M4 11a9 9 0 0 1 9 9"/><path d="M4 4a16 16 0 0 1 16 16"/><circle cx="5" cy="19" r="1"/></svg>`,
  };

  function renderStudioEmpty(kind, title, desc, actionsHtml = "") {
    const iconSvg = EMPTY_ICONS[kind] || EMPTY_ICONS.now;
    return `
      <div class="empty-studio">
        <div class="empty-studio-emblem" aria-hidden="true">
          ${iconSvg}
          <span class="empty-studio-accent" aria-hidden="true"></span>
        </div>
        ${title ? `<h2 class="empty-title">${escapeHtml(title)}</h2>` : ""}
        <p class="empty-desc">${escapeHtml(desc)}</p>
        ${actionsHtml ? `<div class="empty-actions">${actionsHtml}</div>` : ""}
      </div>
    `;
  }

  function filterTracksByQuery(tracks, query) {
    const q = (query || "").trim().toLowerCase();
    if (!q) return tracks || [];
    return (tracks || []).filter((tr) => {
      const hay = `${tr.title || ""} ${tr.artistName || ""} ${tr.genre || ""}`.toLowerCase();
      return hay.includes(q);
    });
  }

  function renderMosaicCover(tracks, fallbackKind) {
    const arts = [];
    const seen = new Set();
    for (const tr of tracks || []) {
      if (tr && tr.artworkUrl && !seen.has(tr.artworkUrl)) {
        seen.add(tr.artworkUrl);
        arts.push(tr.artworkUrl);
        if (arts.length === 4) break;
      }
    }
    if (arts.length >= 4) {
      return `
        <div class="collection-mosaic is-grid" aria-hidden="true">
          ${arts.map((u) => `<img class="mosaic-cell" src="${escapeHtml(mobileArtUrl(u, true))}" alt="" decoding="async" referrerpolicy="no-referrer" />`).join("")}
        </div>
      `;
    }
    if (arts.length > 0) {
      return `
        <div class="collection-mosaic" aria-hidden="true">
          <img class="mosaic-single" src="${escapeHtml(mobileArtUrl(arts[0], false))}" alt="" decoding="async" referrerpolicy="no-referrer" />
        </div>
      `;
    }
    return `<div class="collection-mosaic is-empty" aria-hidden="true">${EMPTY_ICONS[fallbackKind] || EMPTY_ICONS.playlists}</div>`;
  }

  function renderCollectionHero({ title, kicker, tracks, fallbackKind, extraMeta = "", actionHtml = "" }) {
    const totalMs = (tracks || []).reduce((acc, tr) => acc + (Number(tr && tr.durationMs) || 0), 0);
    const metaParts = [formatTrackCount((tracks || []).length)];
    if (totalMs > 0) metaParts.push(formatDurationVerbose(totalMs));
    if (extraMeta) metaParts.push(extraMeta);
    const leadArt = ((tracks || []).find((tr) => tr && tr.artworkUrl) || {}).artworkUrl || "";
    return `
      <section class="collection-hero">
        ${leadArt && !MOBILE_OPT ? `<img class="hero-art-backdrop" src="${escapeHtml(mobileArtUrl(leadArt, true))}" alt="" decoding="async" referrerpolicy="no-referrer" />` : ""}
        ${renderMosaicCover(tracks, fallbackKind)}
        <div class="collection-hero-body">
          ${kicker ? `<div class="collection-hero-kicker">${escapeHtml(kicker)}</div>` : ""}
          <h1 class="page-title">${escapeHtml(title)}</h1>
          <div class="collection-hero-meta">${escapeHtml(metaParts.join(" · "))}</div>
        </div>
        ${actionHtml ? `<div class="collection-hero-actions">${actionHtml}</div>` : ""}
      </section>
    `;
  }

  function renderCollectionToolbar(filterKey, count, playAllId, shuffleId, filterInputId) {
    const q = state.filters[filterKey] || "";
    const disabled = count === 0 ? "disabled" : "";
    return `
      <div class="collection-toolbar">
        <div class="collection-toolbar-left">
          <button class="btn-accent" id="${playAllId}" type="button" ${disabled}>${PLAY_SVG}<span>${escapeHtml(t("playAll"))}</span></button>
          <button class="btn-secondary" id="${shuffleId}" type="button" ${disabled}>${escapeHtml(t("shufflePlay"))}</button>
        </div>
        <div class="list-filter-box">
          <svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><circle cx="11" cy="11" r="8"/><line x1="21" y1="21" x2="16.65" y2="16.65"/></svg>
          <input id="${filterInputId}" class="list-filter-input" type="search" autocomplete="off" spellcheck="false" value="${escapeHtml(q)}" placeholder="${escapeHtml(t("filterPlaceholder"))}" />
        </div>
      </div>
    `;
  }

  function mountCollectionControls({ filterKey, inputId, wrapId, listId, playAllId, shuffleId, tracks, ctx, opts = {} }) {
    const getVisible = () => filterTracksByQuery(tracks, state.filters[filterKey] || "");
    const redrawFiltered = () => {
      const wrap = document.getElementById(wrapId);
      if (!wrap) return;
      const visible = getVisible();
      if (visible.length === 0) {
        wrap.innerHTML = `<p class="panel-empty-hint">${escapeHtml(t("noFilteredTracks"))}</p>`;
      } else {
        wrap.innerHTML = renderTrackList(visible, listId, false, opts);
        bindTrackListEvents(document.getElementById(listId), visible, ctx, opts);
      }
    };
    const playAll = document.getElementById(playAllId);
    if (playAll) {
      playAll.addEventListener("click", () => {
        const vis = getVisible();
        if (vis.length > 0) playTracks(vis, 0, ctx);
      });
    }
    const shuf = document.getElementById(shuffleId);
    if (shuf) {
      shuf.addEventListener("click", () => {
        const vis = getVisible();
        if (vis.length > 0) {
          if (!state.queue.shuffle) send("toggleShuffle");
          playTracks(vis, Math.floor(Math.random() * vis.length), ctx);
        }
      });
    }
    const inp = document.getElementById(inputId);
    if (inp) {
      inp.addEventListener("input", (e) => {
        state.filters[filterKey] = e.target.value;
        redrawFiltered();
      });
    }
    bindTrackListEvents(document.getElementById(listId), getVisible(), ctx, opts);
  }

  function renderAuthPrompt(desc) {
    return renderStudioEmpty(
      "auth",
      t("authNeededTitle"),
      desc,
      `<button class="btn-accent js-auth-btn" type="button" ${state.authModalOpen ? "disabled" : ""}>${escapeHtml(state.authModalOpen ? t("signingIn") : t("signInFull"))}</button>
       <button class="btn-secondary js-token-btn" type="button">${escapeHtml(t("signInToken"))}</button>`
    );
  }

  function bindAuthPrompt(root) {
    const btn = root.querySelector(".js-auth-btn");
    if (btn) btn.addEventListener("click", () => send("signIn"));
    const tBtn = root.querySelector(".js-token-btn");
    if (tBtn) tBtn.addEventListener("click", openTokenModal);
  }

  function gatherRecentMixesForDiscover(sections) {
    const seen = new Set();
    const out = [];
    const addIfValid = (pl) => {
      if (!pl || !pl.title || isTrackStationPlaylist(pl)) return;
      const key = pl.urn || (pl.id > 0 ? String(pl.id) : pl.title);
      if (!key || seen.has(key)) return;
      seen.add(key);
      out.push(pl);
    };
    (state.recentMixes.mixes || []).forEach(addIfValid);
    (sections || []).forEach((sec) => {
      if ((sec.urn || "").includes("recently-played")) {
        (sec.items || []).forEach(addIfValid);
      }
    });
    return out;
  }

  function renderRecentMixesPanelContent(recentMixItems) {
    const playingNow = isAudioActivelyPlaying();
    const recentMixesSlice = recentMixItems.slice(0, 7);
    return `
      <div class="section-head">
        <div class="section-head-left">
          <h2 class="section-title">${escapeHtml(t("recentMixesTitle"))}</h2>
          <span class="section-meta">${recentMixItems.length}</span>
        </div>
      </div>
      ${recentMixesSlice.length > 0
        ? `<div class="recent-mix-list">
            ${recentMixesSlice.map((pl, idx) => {
              const active = isActivePlaylistContext(pl);
              const showPause = active && playingNow;
              return `
                <div class="recent-mix-item ${active ? "is-playing" : ""}" ${playlistDataAttrs(pl)} data-pl-idx="${idx}" role="button" tabindex="0">
                  <div class="recent-mix-art-wrap">
                    ${PLACEHOLDER_DISC}
                    ${imgTag(pl.artworkUrl, "recent-mix-art")}
                  </div>
                  <div class="recent-mix-meta">
                    <div class="recent-mix-title">${escapeHtml(cleanPlaylistTitle(pl))}</div>
                    <div class="recent-mix-sub">${escapeHtml(playlistSubtitle(pl, true))}</div>
                  </div>
                  <button class="icon-btn recent-mix-play js-pl-play ${active ? "active" : ""}" data-glyph="${showPause ? "pause" : "play"}" data-play-pl-idx="${idx}" type="button" title="${escapeHtml(showPause ? t("pausePlayback") : t("playAll"))}">
                    ${showPause ? PAUSE_SVG : PLAY_SVG}
                  </button>
                </div>
              `;
            }).join("")}
          </div>`
        : `<p class="panel-empty-hint">${escapeHtml(t("recentMixesEmpty"))}</p>`}
    `;
  }

  function renderRecentTracksPanelContent() {
    const allTracks = state.history.tracks || [];
    const recentTracksSlice = allTracks.slice(0, 7);
    return `
      <div class="section-head">
        <div class="section-head-left">
          <h2 class="section-title">${escapeHtml(t("recentTracksTitle"))}</h2>
          <span class="section-meta">${allTracks.length}</span>
        </div>
        ${recentTracksSlice.length > 0 ? `<button class="btn-ghost btn-compact" id="btnAllRecentTracks" type="button">${escapeHtml(t("allHistoryBtn"))}</button>` : ""}
      </div>
      ${recentTracksSlice.length > 0
        ? renderTrackList(recentTracksSlice, "discoverRecentTracksList", true)
        : `<p class="panel-empty-hint">${escapeHtml(t("recentTracksEmpty"))}</p>`}
    `;
  }

  function updateDiscoverRecentPanelsInPlace() {
    if (state.view !== "discover" || state.discover.loading) return false;
    const mixPanel = document.getElementById("discoverRecentMixesPanel");
    const trackPanel = document.getElementById("discoverRecentTracksPanel");
    if (!mixPanel || !trackPanel) return false;

    const recentMixItems = gatherRecentMixesForDiscover(state.discover.sections);
    const recentMixesSlice = recentMixItems.slice(0, 7);
    mixPanel.innerHTML = renderRecentMixesPanelContent(recentMixItems);
    bindPlaylistGridEvents(mixPanel, recentMixesSlice);

    const recentTracksSlice = (state.history.tracks || []).slice(0, 7);
    trackPanel.innerHTML = renderRecentTracksPanelContent();
    const allHist = document.getElementById("btnAllRecentTracks");
    if (allHist) allHist.addEventListener("click", () => navigateTo("history"));
    bindTrackListEvents(document.getElementById("discoverRecentTracksList"), recentTracksSlice, { kind: "history", id: 0, urn: "", title: t("history"), permalinkUrl: "" });
    syncPlayingStateInDom();
    return true;
  }

  function getMixHubCollections() {
    const seen = new Set();
    const keyOf = (pl) => (pl && (pl.urn || (pl.id ? `id:${pl.id}` : ""))) || cleanPlaylistTitle(pl);
    const pushUnique = (target, pl) => {
      if (!pl) return;
      const k = keyOf(pl);
      if (!k || seen.has(k)) return;
      seen.add(k);
      target.push(pl);
    };

    let madeForYouSection = null;
    let moodsSection = null;
    const otherSections = [];
    (state.discover.sections || []).forEach((sec) => {
      const urn = sec.urn || "";
      if (urn.includes("recently-played")) return;
      if (urn.includes("made-for-you") && !madeForYouSection) madeForYouSection = sec;
      else if (urn.includes("your-moods") && !moodsSection) moodsSection = sec;
      else otherSections.push(sec);
    });

    const recentMixItems = gatherRecentMixesForDiscover(state.discover.sections);
    const dailyDrops = [];
    const personalMixes = [];

    if (madeForYouSection) {
      (madeForYouSection.items || []).forEach((pl) => pushUnique(dailyDrops, pl));
    }
    if (moodsSection) {
      (moodsSection.items || []).forEach((pl) => pushUnique(personalMixes, pl));
    }

    // Surface persisted Daily Drops / Weekly Wave / Your Mix collections even when signed out
    recentMixItems.forEach((pl) => {
      const rawTitle = (pl.title || "").toLowerCase();
      if (rawTitle.includes("daily") || rawTitle.includes("weekly") || rawTitle.includes("drop") || rawTitle.includes("wave")) {
        pushUnique(dailyDrops, pl);
      } else if (rawTitle.includes("mix") || pl.isMix) {
        pushUnique(personalMixes, pl);
      }
    });

    return {
      madeForYouSection,
      moodsSection,
      otherSections,
      recentMixItems,
      dailyDrops,
      personalMixes,
    };
  }

  function startSeedMixFromTrack(tr) {
    if (!tr || !tr.id) return;
    state.mixLab.query = tr.title || "";
    state.mixLab.seeds = [tr];
    state.mixLab.candidates = [];
    state.mixLab.loading = true;
    navigateTo("mixlab");
    send("generateCustomMix", {
      query: tr.title || "",
      seedTrackIds: [tr.id],
      title: tr.title || "",
      autoPlay: false,
    });
  }

  function renderDiscoverView(root) {
    if (state.discover.loading) {
      root.innerHTML = `<div class="main-inner"><div class="skeleton-grid">${"<div class='skeleton-card'></div>".repeat(8)}</div></div>`;
      return;
    }

    const sectionBindings = [];
    const hub = getMixHubCollections();
    const { madeForYouSection, moodsSection, otherSections, recentMixItems, dailyDrops, personalMixes } = hub;

    const playingNow = isAudioActivelyPlaying();
    const spotlightMix = dailyDrops[0]
      || personalMixes[0]
      || recentMixItems[0]
      || (otherSections[0] && otherSections[0].items[0])
      || null;

    const combinedMade = [...dailyDrops, ...personalMixes];
    const madeItems = combinedMade.length > 0
      ? combinedMade
      : (otherSections.length && otherSections[0].items.length ? otherSections[0].items.slice(0, 3) : []);

    let html = `
      <div class="main-inner">
        <div class="page-header">
          <div>
            <h1 class="page-title">${escapeHtml(t("discover"))}</h1>
            <p class="page-sub">${escapeHtml(t("discoverSub"))}</p>
          </div>
          <div class="page-actions">
            <button class="btn-secondary btn-compact" id="btnDiscoverWave" type="button">
              ${WAVE_SVG}
              <span>${escapeHtml(t("waveTab"))}</span>
            </button>
          </div>
        </div>
    `;

    // Band 1: Studio Spotlight + Daily Drops / Personal Quick Access (matte Surface, zero blurred blobs)
    if (spotlightMix) {
      const spotActive = isActivePlaylistContext(spotlightMix);
      const spotPlayLabel = spotActive
        ? (playingNow ? t("pausePlayback") : t("continuePlayback"))
        : t("playMix");
      const spotSub = playlistSubtitle(spotlightMix);
      const spotDesc = (spotlightMix.description || "").trim();
      const spotCleanDesc = spotDesc && spotDesc !== spotSub ? spotDesc : "";
      const madeTitle = madeForYouSection ? madeForYouSection.title : t("dailyDropsSection");

      html += `<div class="discover-hero-row">`;
      html += `
        <div class="spotlight-card ${spotActive ? "is-playing" : ""}" id="discoverSpotlight" ${playlistDataAttrs(spotlightMix)} data-pl-default-sub="${escapeHtml(spotSub)}">
          ${spotlightMix.artworkUrl && !MOBILE_OPT ? `<img class="spotlight-backdrop" src="${escapeHtml(mobileArtUrl(spotlightMix.artworkUrl, true))}" alt="" decoding="async" referrerpolicy="no-referrer" />` : ""}
          <div class="spotlight-art-wrap" id="btnSpotArt">
            <span class="spotlight-vinyl" aria-hidden="true"></span>
            ${PLACEHOLDER_DISC}
            ${imgTag(spotlightMix.artworkUrl, "spotlight-art", true)}
          </div>
          <div class="spotlight-body">
            <div class="spotlight-kicker ${spotActive ? "is-live" : ""}">
              <span class="spotlight-kicker-dot" aria-hidden="true"></span>
              <span>${escapeHtml(spotActive ? t("playingNowTag") : spotSub)}</span>
            </div>
            <h1 class="spotlight-title">${escapeHtml(cleanPlaylistTitle(spotlightMix))}</h1>
            ${spotCleanDesc ? `<p class="spotlight-desc">${escapeHtml(spotCleanDesc)}</p>` : ""}
            <div class="spotlight-actions">
              <button class="btn-accent js-pl-play" id="btnSpotPlay" data-glyph="${spotActive && playingNow ? "pause" : "play"}" type="button">
                ${spotActive && playingNow ? PAUSE_SVG : PLAY_SVG}
                <span>${escapeHtml(spotPlayLabel)}</span>
              </button>
              <button class="btn-secondary" id="btnSpotOpen" type="button">${escapeHtml(t("openTracklist"))}</button>
            </div>
          </div>
        </div>
      `;

      if (madeItems.length > 0) {
        const bindId = sectionBindings.length;
        sectionBindings.push(madeItems);
        html += `
          <div class="feature-stack-panel" data-bind-idx="${bindId}">
            <div class="feature-panel-head">
              <h2 class="feature-panel-title">${escapeHtml(madeTitle)}</h2>
              <button class="btn-ghost btn-compact" id="btnDiscoverAllMixes" type="button">${escapeHtml(t("allMixesBtn"))} →</button>
            </div>
            <div class="feature-quick-grid">
              ${madeItems.slice(0, 3).map((pl, idx) => {
                const active = isActivePlaylistContext(pl);
                const showPause = active && playingNow;
                return `
                  <div class="feature-row-card ${active ? "is-playing" : ""}" ${playlistDataAttrs(pl)} data-pl-idx="${idx}" role="button" tabindex="0">
                    <div class="feature-row-art-wrap">
                      ${PLACEHOLDER_DISC}
                      ${imgTag(pl.artworkUrl, "feature-row-art", true)}
                    </div>
                    <div class="feature-row-info">
                      <div class="feature-row-title">${escapeHtml(cleanPlaylistTitle(pl))}</div>
                      <div class="feature-row-sub">${escapeHtml(playlistSubtitle(pl, true))}</div>
                    </div>
                    <button class="feature-play-btn js-pl-play" data-glyph="${showPause ? "pause" : "play"}" data-play-pl-idx="${idx}" type="button" title="${escapeHtml(showPause ? t("pausePlayback") : t("playAll"))}">
                      ${showPause ? PAUSE_SVG : PLAY_SVG}
                    </button>
                  </div>
                `;
              }).join("")}
            </div>
          </div>
        `;
      }
      html += `</div>`;
    }

    // Band 2: Personal Mixes Horizontal Shelf
    const personalShelfItems = moodsSection && moodsSection.items.length
      ? moodsSection.items
      : personalMixes;
    if (personalShelfItems.length > 0) {
      const bindId = sectionBindings.length;
      sectionBindings.push(personalShelfItems);
      html += `
        <section class="section" data-bind-idx="${bindId}">
          <div class="section-head">
            <div class="section-head-left">
              <h2 class="section-title">${escapeHtml(moodsSection ? moodsSection.title : t("yourMixesSection"))}</h2>
              <span class="section-meta">${personalShelfItems.length}</span>
            </div>
            <div class="shelf-nav">
              <button class="btn-ghost btn-compact" id="btnDiscoverShelfAllMixes" type="button">${escapeHtml(t("allMixesBtn"))}</button>
              <button class="icon-btn js-shelf-prev" data-shelf="shelfMoods" type="button">${CHEV_L}</button>
              <button class="icon-btn js-shelf-next" data-shelf="shelfMoods" type="button">${CHEV_R}</button>
            </div>
          </div>
          <div id="shelfMoods">
            ${renderPlaylistCardsMarkup(personalShelfItems, "mix-shelf")}
          </div>
        </section>
      `;
    }

    // Band 3: Strictly Separated Dual Column — Recent Mixes (Left) + Recent Tracks (Right)
    const recentTracksSlice = (state.history.tracks || []).slice(0, 7);
    const recentMixesSlice = recentMixItems.slice(0, 7);
    const recentBindId = sectionBindings.length;
    sectionBindings.push(recentMixesSlice);

    html += `<div class="recent-split">`;
    html += `<section class="recent-col" id="discoverRecentMixesPanel" data-bind-idx="${recentBindId}">${renderRecentMixesPanelContent(recentMixItems)}</section>`;
    html += `<section class="recent-col" id="discoverRecentTracksPanel">${renderRecentTracksPanelContent()}</section>`;
    html += `</div>`;

    // Band 4: SoundCloud Chart
    if (state.discover.charts.length > 0) {
      html += `
        <section class="section">
          <div class="section-head">
            <div class="section-head-left">
              <h2 class="section-title">${escapeHtml(t("chartsTitle"))}</h2>
              <span class="section-meta">${escapeHtml(t("chartsSub"))}</span>
            </div>
          </div>
          ${renderTrackList(state.discover.charts.slice(0, 12), "discoverChartsList")}
        </section>
      `;
    }

    // Band 5+: Other Curated Horizontal Shelves
    otherSections.forEach((sec, sIdx) => {
      if (!sec.items || sec.items.length === 0) return;
      const bindId = sectionBindings.length;
      sectionBindings.push(sec.items);
      const shelfId = `shelfOther${sIdx}`;
      html += `
        <section class="section" data-bind-idx="${bindId}">
          <div class="section-head">
            <div class="section-head-left">
              <h2 class="section-title">${escapeHtml(sec.title)}</h2>
              <span class="section-meta">${sec.items.length}</span>
            </div>
            <div class="shelf-nav">
              <button class="icon-btn js-shelf-prev" data-shelf="${shelfId}" type="button">${CHEV_L}</button>
              <button class="icon-btn js-shelf-next" data-shelf="${shelfId}" type="button">${CHEV_R}</button>
            </div>
          </div>
          <div id="${shelfId}">
            ${renderPlaylistCardsMarkup(sec.items, "mix-shelf")}
          </div>
        </section>
      `;
    });

    html += "</div>";
    root.innerHTML = html;

    if (spotlightMix) {
      document.getElementById("btnSpotPlay").addEventListener("click", () => playPlaylistNow(spotlightMix));
      document.getElementById("btnSpotOpen").addEventListener("click", () => openPlaylist(spotlightMix));
      document.getElementById("btnSpotArt").addEventListener("click", () => openPlaylist(spotlightMix));
    }
    const goAll1 = document.getElementById("btnDiscoverAllMixes");
    if (goAll1) goAll1.addEventListener("click", () => navigateTo("mixes"));
    const goAll2 = document.getElementById("btnDiscoverShelfAllMixes");
    if (goAll2) goAll2.addEventListener("click", () => navigateTo("mixes"));

    root.querySelectorAll("[data-bind-idx]").forEach((el) => {
      bindPlaylistGridEvents(el, sectionBindings[Number(el.dataset.bindIdx)]);
    });

    root.querySelectorAll(".js-shelf-prev, .js-shelf-next").forEach((btn) => {
      btn.addEventListener("click", () => {
        const container = document.getElementById(btn.dataset.shelf);
        const shelf = container ? container.querySelector(".mix-shelf") : null;
        if (!shelf) return;
        const delta = Math.max(360, shelf.clientWidth * 0.72) * (btn.classList.contains("js-shelf-prev") ? -1 : 1);
        shelf.scrollBy({ left: delta, behavior: "smooth" });
      });
    });

    const discoverWaveBtn = document.getElementById("btnDiscoverWave");
    if (discoverWaveBtn) {
      discoverWaveBtn.addEventListener("click", () => navigateTo("wave"));
    }
    const allHist = document.getElementById("btnAllRecentTracks");
    if (allHist) allHist.addEventListener("click", () => navigateTo("history"));
    bindTrackListEvents(document.getElementById("discoverRecentTracksList"), recentTracksSlice, { kind: "history", id: 0, urn: "", title: t("history"), permalinkUrl: "" });
    bindTrackListEvents(document.getElementById("discoverChartsList"), state.discover.charts.slice(0, 12), { kind: "chart", id: 0, urn: "", title: t("chartsTitle"), permalinkUrl: "" });
  }

  function renderMixesView(root) {
    if (state.discover.loading) {
      root.innerHTML = `<div class="main-inner"><div class="skeleton-grid">${"<div class='skeleton-card'></div>".repeat(8)}</div></div>`;
      return;
    }

    const hub = getMixHubCollections();
    const { otherSections, recentMixItems, dailyDrops, personalMixes } = hub;
    const sectionBindings = [];

    let html = '<div class="main-inner">';
    html += `
      <div class="page-header">
        <div class="page-header-meta">
          <h1 class="page-title">${escapeHtml(t("mixesTitle"))}</h1>
          <span class="section-meta">${escapeHtml(t("mixesSub"))}</span>
        </div>
        <div class="page-actions">
          <button class="btn-accent" id="btnMixesGoLab" type="button">${escapeHtml(t("mixLabNav"))}</button>
        </div>
      </div>
    `;

    if (dailyDrops.length === 0 && personalMixes.length === 0 && recentMixItems.length === 0) {
      html += renderStudioEmpty(
        "playlists",
        t("mixesTitle"),
        t("mixesSignInHint"),
        `${!state.user ? `<button class="btn-primary js-auth-btn" type="button">${escapeHtml(t("signInFull"))}</button>` : ""}
         <button class="btn-accent" id="btnEmptyMixLab" type="button">${escapeHtml(t("mixLabNav"))}</button>`
      );
    }

    if (dailyDrops.length > 0) {
      const bindId = sectionBindings.length;
      sectionBindings.push(dailyDrops);
      html += `
        <section class="section" data-bind-idx="${bindId}">
          <div class="section-head">
            <div class="section-head-left">
              <h2 class="section-title">${escapeHtml(t("dailyDropsSection"))}</h2>
              <span class="section-meta">${dailyDrops.length}</span>
            </div>
          </div>
          ${renderPlaylistCardsMarkup(dailyDrops, "card-grid")}
        </section>
      `;
    }

    if (personalMixes.length > 0) {
      const bindId = sectionBindings.length;
      sectionBindings.push(personalMixes);
      html += `
        <section class="section" data-bind-idx="${bindId}">
          <div class="section-head">
            <div class="section-head-left">
              <h2 class="section-title">${escapeHtml(t("yourMixesSection"))}</h2>
              <span class="section-meta">${personalMixes.length}</span>
            </div>
          </div>
          ${renderPlaylistCardsMarkup(personalMixes, "card-grid")}
        </section>
      `;
    }

    if (recentMixItems.length > 0) {
      const bindId = sectionBindings.length;
      sectionBindings.push(recentMixItems);
      html += `
        <section class="section" data-bind-idx="${bindId}">
          <div class="section-head">
            <div class="section-head-left">
              <h2 class="section-title">${escapeHtml(t("recentMixesTitle"))}</h2>
              <span class="section-meta">${recentMixItems.length}</span>
            </div>
          </div>
          ${renderPlaylistCardsMarkup(recentMixItems, "card-grid")}
        </section>
      `;
    }

    if (otherSections.length > 0) {
      otherSections.forEach((sec) => {
        if (!sec.items || sec.items.length === 0) return;
        const bindId = sectionBindings.length;
        sectionBindings.push(sec.items);
        html += `
          <section class="section" data-bind-idx="${bindId}">
            <div class="section-head">
              <div class="section-head-left">
                <h2 class="section-title">${escapeHtml(sec.title)}</h2>
                <span class="section-meta">${sec.items.length}</span>
              </div>
            </div>
            ${renderPlaylistCardsMarkup(sec.items, "card-grid")}
          </section>
        `;
      });
    }

    html += "</div>";
    root.innerHTML = html;
    bindAuthPrompt(root);
    const goLab = document.getElementById("btnMixesGoLab");
    if (goLab) goLab.addEventListener("click", () => navigateTo("mixlab"));
    const emptyLab = document.getElementById("btnEmptyMixLab");
    if (emptyLab) emptyLab.addEventListener("click", () => navigateTo("mixlab"));
    root.querySelectorAll("[data-bind-idx]").forEach((el) => {
      bindPlaylistGridEvents(el, sectionBindings[Number(el.dataset.bindIdx)]);
    });
  }

  function formatEpochShort(sec) {
    if (!sec) return "";
    const d = new Date(Number(sec) * 1000);
    if (Number.isNaN(d.getTime())) return "";
    return d.toLocaleDateString(state.lang === "ru" ? "ru-RU" : "en-US", { month: "short", day: "numeric" });
  }

  function renderMixLabView(root) {
    const ml = state.mixLab;
    const saved = ml.savedMixes || [];
    const hist = ml.mixHistory || [];
    const savedIdSet = new Set(saved.map((x) => x.id));
    let activeMix = ml.activeMix;
    if (activeMix && savedIdSet.has(activeMix.id)) {
      activeMix = { ...activeMix, saved: true };
    } else if (activeMix) {
      activeMix = { ...activeMix, saved: false };
    }

    const recentQuick = [];
    const seenQuickIds = new Set();
    [...(state.history.tracks || []), ...(state.likes.tracks || [])].forEach((tr) => {
      if (tr && tr.id && !seenQuickIds.has(tr.id) && recentQuick.length < 8) {
        seenQuickIds.add(tr.id);
        recentQuick.push(tr);
      }
    });
    const seedIds = new Set((ml.seeds || []).map((s) => s.id));

    let html = '<div class="main-inner">';
    html += `
      <div class="page-header">
        <div class="page-header-meta">
          <h1 class="page-title">${escapeHtml(t("mixLabTitle"))}</h1>
        </div>
      </div>
      <p class="page-sub mixlab-lead">${escapeHtml(t("mixLabSub"))}</p>

      <section class="mixlab-builder">
        <form class="mixlab-search-row" id="mixLabForm">
          <div class="mixlab-input-wrap">
            <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><circle cx="11" cy="11" r="8"/><line x1="21" y1="21" x2="16.65" y2="16.65"/></svg>
            <input id="mixLabQueryInput" class="mixlab-query-input" type="search" autocomplete="off" spellcheck="false" value="${escapeHtml(ml.query || "")}" placeholder="${escapeHtml(t("mixLabPlaceholder"))}" />
          </div>
          <button class="btn-accent" id="btnMixLabBuild" type="submit" ${ml.loading ? "disabled" : ""}>${escapeHtml(t("mixLabBuildBtn"))}</button>
          <button class="btn-secondary" id="btnMixLabFind" type="button" ${ml.candidatesLoading ? "disabled" : ""}>${escapeHtml(t("mixLabPickBtn"))}</button>
          ${state.nowPlaying ? `<button class="btn-ghost" id="btnMixLabUseNow" type="button" title="${escapeHtml(state.nowPlaying.title)}">${escapeHtml(t("mixLabUseNowBtn"))}</button>` : ""}
        </form>
    `;

    if (ml.seeds && ml.seeds.length > 0) {
      html += `
        <div class="mixlab-seeds-bar">
          <span class="mixlab-seeds-label">${escapeHtml(t("mixLabSeedsLabel"))} <span class="mono-count">${ml.seeds.length}/12</span></span>
          <div class="mixlab-seeds-list">
            ${ml.seeds.map((s) => `
              <span class="seed-chip">
                ${s.artworkUrl ? `<img class="seed-chip-art" src="${escapeHtml(mobileArtUrl(s.artworkUrl, true))}" alt="" decoding="async" referrerpolicy="no-referrer" />` : ""}
                <span class="seed-chip-text">${escapeHtml(s.title)}</span>
                <button class="seed-chip-rm" data-rm-seed="${s.id}" type="button" aria-label="Remove">×</button>
              </span>
            `).join("")}
          </div>
        </div>
      `;
    }

    if (ml.candidatesLoading) {
      html += `<div class="mixlab-candidates">${renderTrackSkeletons(3)}</div>`;
    } else if (ml.candidates && ml.candidates.length > 0) {
      html += `
        <div class="mixlab-candidates">
          <div class="mixlab-cand-head">
            <span class="mixlab-cand-title">${escapeHtml(t("mixLabCandidatesTitle"))}</span>
            <button class="btn-ghost btn-compact" id="btnMixLabHideCand" type="button">×</button>
          </div>
          <div class="mixlab-cand-list">
            ${ml.candidates.slice(0, 8).map((c, idx) => {
              const inSeeds = seedIds.has(c.id);
              return `
                <div class="mixlab-cand-row">
                  <div class="mixlab-cand-art">${PLACEHOLDER_DISC}${imgTag(c.artworkUrl, "track-thumb")}</div>
                  <div class="mixlab-cand-info">
                    <div class="mixlab-cand-name">${escapeHtml(c.title)}</div>
                    <div class="mixlab-cand-sub">${escapeHtml(c.artistName)} · ${formatCompactNumber(c.playbackCount)}</div>
                  </div>
                  <div class="mixlab-cand-btns">
                    <button class="btn-secondary btn-compact ${inSeeds ? "is-selected" : ""}" data-add-cand="${idx}" type="button">${escapeHtml(inSeeds ? t("mixLabInSeeds") : t("mixLabAddSeed"))}</button>
                    <button class="btn-accent btn-compact" data-build-cand="${idx}" type="button">${escapeHtml(t("mixLabInstantBuild"))}</button>
                  </div>
                </div>
              `;
            }).join("")}
          </div>
        </div>
      `;
    }

    if (recentQuick.length > 0 && (!ml.candidates || ml.candidates.length === 0)) {
      html += `
        <div class="mixlab-quick-row">
          <span class="mixlab-quick-label">${escapeHtml(t("mixLabQuickSeedsLabel"))}</span>
          <div class="genre-pill-row">
            ${recentQuick.map((rt, idx) => `<button class="genre-pill ${seedIds.has(rt.id) ? "active" : ""}" data-quick-seed="${idx}" type="button">${seedIds.has(rt.id) ? "✓ " : "+ "}${escapeHtml(rt.title)}</button>`).join("")}
          </div>
        </div>
      `;
    }

    html += `</section>`;

    // Two-column Split: Left Deck (Active Custom Mix) + Right Rail (Saved & History)
    html += `<div class="mixlab-split">`;
    html += `<div class="mixlab-stage">`;
    if (ml.loading) {
      html += `<div class="mixlab-loading-note">${escapeHtml(t("mixLabGenerating"))}</div>`;
      html += renderTrackSkeletons(8);
    } else if (activeMix && activeMix.tracks && activeMix.tracks.length > 0) {
      const seedText = (activeMix.seeds || []).map((s) => s.title).filter(Boolean).join(", ");
      const dateStr = formatEpochShort(activeMix.createdAtSec);
      const extraMeta = [seedText ? `${t("mixLabSeedPrefix")} ${seedText}` : "", dateStr].filter(Boolean).join(" · ");
      const isSaved = Boolean(activeMix.saved);
      html += renderCollectionHero({
        title: activeMix.title,
        kicker: t("mixLabNav"),
        tracks: activeMix.tracks,
        fallbackKind: "playlists",
        extraMeta,
        actionHtml: `
          <button class="btn-accent" id="btnMixLabPlayAll" type="button">${PLAY_SVG}<span>${escapeHtml(t("playAll"))}</span></button>
          <button class="btn-secondary" id="btnMixLabRebuild" type="button" ${ml.loading ? "disabled" : ""}>${escapeHtml(t("mixLabRegenBtn"))}</button>
          <button class="btn-secondary" id="btnMixLabShuffle" type="button">${escapeHtml(t("shufflePlay"))}</button>
          <button class="btn-secondary ${isSaved ? "is-saved" : ""}" id="btnMixLabSaveToggle" type="button">${escapeHtml(isSaved ? t("mixLabSavedActiveBtn") : t("mixLabSaveBtn"))}</button>
        `,
      });
      html += renderTrackList(activeMix.tracks, "mixLabTrackList");
    } else {
      html += renderStudioEmpty("wave", t("mixLabEmptyTitle"), t("mixLabEmptyDesc"));
    }
    html += `</div>`;

    const railList = ml.railTab === "history" ? hist : saved;
    html += `
      <aside class="mixlab-rail">
        <div class="mixlab-rail-head">
          <div class="now-tabs">
            <button class="now-tab-btn ${ml.railTab !== "history" ? "active" : ""}" data-rail-tab="saved" type="button">${escapeHtml(t("mixLabSavedTab"))} <span class="tab-badge">${saved.length}</span></button>
            <button class="now-tab-btn ${ml.railTab === "history" ? "active" : ""}" data-rail-tab="history" type="button">${escapeHtml(t("mixLabHistoryTab"))} <span class="tab-badge">${hist.length}</span></button>
          </div>
          ${ml.railTab === "history" && hist.length > 0 ? `<button class="btn-ghost btn-compact" id="btnClearMixHistory" type="button">${escapeHtml(t("clear"))}</button>` : ""}
        </div>
        <div class="mixlab-rail-list">
    `;

    if (railList.length === 0) {
      html += `<p class="panel-empty-hint">${escapeHtml(ml.railTab === "history" ? t("mixLabHistoryEmpty") : t("mixLabSavedEmpty"))}</p>`;
    } else {
      railList.forEach((m, idx) => {
        const isCurrent = activeMix && activeMix.id === m.id;
        const seedLabel = (m.seeds || []).map((s) => s.title).filter(Boolean).join(", ") || m.query || "";
        const dateLabel = formatEpochShort(m.createdAtSec);
        const totalMs = (m.tracks || []).reduce((acc, x) => acc + (Number(x.durationMs) || 0), 0);
        const isSavedItem = savedIdSet.has(m.id);
        html += `
          <div class="mix-saved-card ${isCurrent ? "active" : ""}" data-open-mix="${escapeHtml(m.id)}" role="button" tabindex="0">
            <div class="mix-saved-thumb">${renderMosaicCover(m.tracks, "playlists")}</div>
            <div class="mix-saved-info">
              <div class="mix-saved-title">${escapeHtml(m.title)}</div>
              <div class="mix-saved-sub">${escapeHtml(seedLabel ? `${t("mixLabSeedPrefix")} ${seedLabel}` : formatTrackCount((m.tracks || []).length))}</div>
              <div class="mix-saved-meta">${escapeHtml(formatTrackCount((m.tracks || []).length))}${totalMs > 0 ? ` · ${escapeHtml(formatDurationVerbose(totalMs))}` : ""}${dateLabel ? ` · ${escapeHtml(dateLabel)}` : ""}</div>
            </div>
            <div class="mix-saved-actions">
              <button class="icon-btn" data-play-cmix="${escapeHtml(m.id)}" type="button" title="${escapeHtml(t("playAll"))}">${PLAY_SVG}</button>
              <button class="icon-btn ${isSavedItem ? "active" : ""}" data-bm-cmix="${escapeHtml(m.id)}" type="button" title="${escapeHtml(isSavedItem ? t("mixLabDeleteSaved") : t("mixLabSaveBtn"))}">
                <svg width="14" height="14" viewBox="0 0 24 24" fill="${isSavedItem ? "currentColor" : "none"}" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><path d="M19 21l-7-5-7 5V5a2 2 0 0 1 2-2h10a2 2 0 0 1 2 2z"/></svg>
              </button>
              <button class="icon-btn" data-del-cmix="${escapeHtml(m.id)}" data-del-mode="${ml.railTab === "history" ? "history" : "saved"}" type="button" title="×">
                <svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"><line x1="18" y1="6" x2="6" y2="18"/><line x1="6" y1="6" x2="18" y2="18"/></svg>
              </button>
            </div>
          </div>
        `;
      });
    }

    html += `</div></aside></div></div>`;
    root.innerHTML = html;

    const queryInp = document.getElementById("mixLabQueryInput");
    if (queryInp) {
      queryInp.addEventListener("input", (e) => {
        state.mixLab.query = e.target.value;
      });
    }
    const form = document.getElementById("mixLabForm");
    if (form) {
      form.addEventListener("submit", (e) => {
        e.preventDefault();
        const q = (state.mixLab.query || "").trim();
        const seedIds = (state.mixLab.seeds || []).map((s) => s.id).filter(Boolean);
        if (!q && seedIds.length === 0) return;
        state.mixLab.loading = true;
        state.mixLab.candidates = [];
        renderMain();
        send("generateCustomMix", { query: q, seedTrackIds: seedIds, title: "", autoPlay: false });
      });
    }
    const findBtn = document.getElementById("btnMixLabFind");
    if (findBtn) {
      findBtn.addEventListener("click", () => {
        const q = (state.mixLab.query || "").trim();
        if (!q) {
          if (queryInp) queryInp.focus();
          return;
        }
        state.mixLab.candidatesLoading = true;
        renderMain();
        send("searchMixCandidates", { query: q });
      });
    }
    const useNowBtn = document.getElementById("btnMixLabUseNow");
    if (useNowBtn && state.nowPlaying) {
      useNowBtn.addEventListener("click", () => {
        if (!state.mixLab.seeds.some((s) => s.id === state.nowPlaying.id)) {
          state.mixLab.seeds = [...state.mixLab.seeds.slice(0, 11), state.nowPlaying];
        }
        renderMain();
      });
    }
    root.querySelectorAll("[data-rm-seed]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const sid = Number(btn.dataset.rmSeed);
        state.mixLab.seeds = (state.mixLab.seeds || []).filter((s) => s.id !== sid);
        renderMain();
      });
    });
    const hideCandBtn = document.getElementById("btnMixLabHideCand");
    if (hideCandBtn) {
      hideCandBtn.addEventListener("click", () => {
        state.mixLab.candidates = [];
        renderMain();
      });
    }
    root.querySelectorAll("[data-add-cand]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const tr = state.mixLab.candidates[Number(btn.dataset.addCand)];
        if (!tr) return;
        const exists = state.mixLab.seeds.some((s) => s.id === tr.id);
        if (exists) {
          state.mixLab.seeds = state.mixLab.seeds.filter((s) => s.id !== tr.id);
        } else {
          state.mixLab.seeds = [...state.mixLab.seeds.slice(0, 11), tr];
        }
        renderMain();
      });
    });
    root.querySelectorAll("[data-build-cand]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const tr = state.mixLab.candidates[Number(btn.dataset.buildCand)];
        if (tr) startSeedMixFromTrack(tr);
      });
    });
    root.querySelectorAll("[data-quick-seed]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const tr = recentQuick[Number(btn.dataset.quickSeed)];
        if (!tr) return;
        const exists = state.mixLab.seeds.some((s) => s.id === tr.id);
        if (exists) {
          state.mixLab.seeds = state.mixLab.seeds.filter((s) => s.id !== tr.id);
        } else {
          state.mixLab.seeds = [...state.mixLab.seeds.slice(0, 11), tr];
        }
        renderMain();
      });
    });

    if (activeMix && activeMix.tracks && activeMix.tracks.length > 0) {
      const mixCtx = { kind: "mix", id: 0, urn: `local:custom_mix:${activeMix.id}`, title: activeMix.title, permalinkUrl: "" };
      const playAllBtn = document.getElementById("btnMixLabPlayAll");
      if (playAllBtn) {
        playAllBtn.addEventListener("click", () => send("playCustomMix", { id: activeMix.id, startIndex: 0, shuffle: false }));
      }
      const rebuildBtn = document.getElementById("btnMixLabRebuild");
      if (rebuildBtn) {
        rebuildBtn.addEventListener("click", () => {
          const seedList = (activeMix.seeds && activeMix.seeds.length > 0) ? activeMix.seeds : (state.mixLab.seeds || []);
          const seedIdsList = seedList.map((s) => s.id).filter(Boolean);
          const seedIdSet = new Set(seedIdsList);
          const excludeIds = (activeMix.tracks || [])
            .map((x) => x.id)
            .filter((id) => id > 0 && !seedIdSet.has(id));
          state.mixLab.seeds = [...seedList];
          state.mixLab.query = activeMix.query || activeMix.title || "";
          state.mixLab.loading = true;
          state.mixLab.candidates = [];
          renderMain();
          send("generateCustomMix", {
            query: state.mixLab.query,
            seedTrackIds: seedIdsList,
            excludeTrackIds: excludeIds,
            rebuild: true,
            title: activeMix.title || "",
            autoPlay: false,
          });
        });
      }
      const shufBtn = document.getElementById("btnMixLabShuffle");
      if (shufBtn) {
        shufBtn.addEventListener("click", () => {
          const rnd = Math.floor(Math.random() * activeMix.tracks.length);
          send("playCustomMix", { id: activeMix.id, startIndex: rnd, shuffle: true });
        });
      }
      const saveBtn = document.getElementById("btnMixLabSaveToggle");
      if (saveBtn) {
        saveBtn.addEventListener("click", () => {
          if (savedIdSet.has(activeMix.id)) {
            send("deleteSavedCustomMix", { id: activeMix.id });
          } else {
            send("saveCustomMix", { id: activeMix.id, title: activeMix.title });
          }
        });
      }
      bindTrackListEvents(document.getElementById("mixLabTrackList"), activeMix.tracks, mixCtx, { forceSequential: true });
    }

    root.querySelectorAll("[data-rail-tab]").forEach((btn) => {
      btn.addEventListener("click", () => {
        state.mixLab.railTab = btn.dataset.railTab;
        renderMain();
      });
    });
    const clrMixHist = document.getElementById("btnClearMixHistory");
    if (clrMixHist) {
      clrMixHist.addEventListener("click", () => send("clearCustomMixHistory"));
    }
    root.querySelectorAll("[data-open-mix]").forEach((card) => {
      card.addEventListener("click", (e) => {
        if (e.target.closest("button")) return;
        const mid = card.dataset.openMix;
        const found = saved.find((x) => x.id === mid) || hist.find((x) => x.id === mid);
        if (found) {
          state.mixLab.activeMix = found;
          renderMain();
        }
      });
    });
    root.querySelectorAll("[data-play-cmix]").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        send("playCustomMix", { id: btn.dataset.playCmix, startIndex: 0, shuffle: false });
      });
    });
    root.querySelectorAll("[data-bm-cmix]").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        const mid = btn.dataset.bmCmix;
        if (savedIdSet.has(mid)) {
          send("deleteSavedCustomMix", { id: mid });
        } else {
          send("saveCustomMix", { id: mid, title: "" });
        }
      });
    });
    root.querySelectorAll("[data-del-cmix]").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        const mid = btn.dataset.delCmix;
        if (btn.dataset.delMode === "history") {
          send("deleteCustomMixHistory", { id: mid });
        } else {
          send("deleteSavedCustomMix", { id: mid });
        }
      });
    });
  }

  function renderMain() {
    const root = document.getElementById("mainView");

    if (state.view === "discover") {
      renderDiscoverView(root);
      return;
    }

    if (state.view === "mixes") {
      renderMixesView(root);
      return;
    }

    if (state.view === "mixlab") {
      renderMixLabView(root);
      return;
    }

    if (state.view === "dj" && state.djMixEnabled) {
      renderDjView(root);
      return;
    }

    let html = '<div class="main-inner">';

    if (state.view === "now") {
      const tr = state.nowPlaying;
      if (!tr) {
        html += `<div class="page-header"><h1 class="page-title">${escapeHtml(t("nowPlayingNav"))}</h1></div>`;
        html += renderStudioEmpty(
          "now",
          t("nothingPlaying"),
          t("emptyNowPlaying"),
          `<button class="btn-accent" id="btnEmptyNowWave" type="button">${PLAY_SVG}<span>${escapeHtml(t("openWaveBtn"))}</span></button>
           <button class="btn-secondary" id="btnEmptyNowDiscover" type="button">${escapeHtml(t("openDiscoverBtn"))}</button>`
        );
        html += `</div>`;
        root.innerHTML = html;
        const ew = document.getElementById("btnEmptyNowWave");
        if (ew) ew.addEventListener("click", () => navigateTo("wave"));
        const ed = document.getElementById("btnEmptyNowDiscover");
        if (ed) ed.addEventListener("click", () => navigateTo("discover"));
        return;
      }
      const durMs = Math.max(1, Number(tr.durationMs || 0));
      const tags = parseTagList(tr.tagList);
      const createdDate = formatShortDate(tr.createdAt);
      const descText = (tr.description || "").trim();
      const commentsObj = state.comments.trackId === tr.id ? state.comments : { items: [], nextHref: "", loading: false, error: "" };
      const comments = commentsObj.items || [];
      const pinnedComments = comments.filter((c) => Number(c.timestampMs || 0) >= 0).slice(0, 48);
      const commentCountLabel = tr.commentCount > 0 ? tr.commentCount : comments.length;
      const tab = state.nowTab === "comments" ? "comments" : "related";
      const curPosMs = Math.max(0, Math.round((state.progress.positionSec || 0) * 1000));
      requestLyrics(tr);

      html += `
        <div class="now-stage">
          ${tr.artworkUrl && !MOBILE_OPT ? `<img class="now-stage-backdrop" src="${escapeHtml(mobileArtUrl(tr.artworkUrl, true))}" alt="" decoding="async" referrerpolicy="no-referrer" />` : ""}
          <div class="now-studio-grid">
            <div class="now-deck-card">
              <div class="now-deck-cover">
                ${PLACEHOLDER_DISC}
                ${imgTag(tr.artworkUrl, "detail-cover")}
              </div>
              <div>
                <div class="detail-kind">${escapeHtml(t("trackLabel"))}${tr.genre ? " · " + escapeHtml(tr.genre) : ""}</div>
                <h1 class="detail-title now-title">${escapeHtml(tr.title)}</h1>
                <div class="detail-meta now-artist-row">
                  <button class="track-artist-btn now-artist-btn" id="btnNowArtist" type="button">${escapeHtml(tr.artistName)}</button>
                  ${tr.artistId > 0 ? `<button class="btn-follow-mini ${isArtistFollowed(tr.artistId) ? "active" : ""}" id="btnNowFollow" data-follow-artist="${tr.artistId}" type="button">${escapeHtml(isArtistFollowed(tr.artistId) ? t("followingArtist") : t("follow"))}</button>` : ""}
                </div>
                ${state.playbackContext && state.playbackContext.title ? `<div class="now-context-hint">${escapeHtml(t("fromContextPrefix"))} ${escapeHtml(state.playbackContext.title)}</div>` : ""}
              </div>
              <div class="now-hero-stats">
                <span>${formatNumber(tr.playbackCount)} ${escapeHtml(t("playsWord"))}</span>
                <span>${formatNumber(tr.likesCount)} ${escapeHtml(t("likes").toLowerCase())}</span>
                <span>${formatTime((tr.durationMs || 0) / 1000)}</span>
                ${state.codecLabel ? `<span>${escapeHtml(state.codecLabel)}</span>` : ""}
              </div>
              <div class="detail-actions">
                <button class="btn-accent" id="btnNowStation" type="button">${escapeHtml(t("station"))}</button>
                <button class="btn-secondary ${tr.liked ? "active" : ""} ${state.pendingLikes.has(tr.id) ? "is-pending" : ""}" id="btnNowLike" type="button">${escapeHtml(tr.liked ? t("liked") : t("like"))}</button>
              </div>
              <button class="btn-secondary btn-compact now-seed-btn" id="btnNowMixLab" type="button">${escapeHtml(t("mixLabSeedAction"))}</button>
              <div class="deck-mini-actions">
                ${state.user ? `<button class="icon-btn deck-tool-btn" id="btnNowAddPl" type="button" title="${escapeHtml(t("addToPlaylist"))}">
                  <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5"><line x1="12" y1="5" x2="12" y2="19"/><line x1="5" y1="12" x2="19" y2="12"/></svg>
                </button>` : ""}
                <button class="icon-btn deck-tool-btn ${isTrackReposted(tr) ? "active" : ""}" id="btnNowRepost" type="button" title="${escapeHtml(isTrackReposted(tr) ? t("repostedBtn") : t("repostBtn"))}">
                  <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><polyline points="17 1 21 5 17 9"/><path d="M3 11V9a4 4 0 0 1 4-4h14"/><polyline points="7 23 3 19 7 15"/><path d="M21 13v2a4 4 0 0 1-4 4H3"/></svg>
                </button>
                <button class="icon-btn deck-tool-btn ${tr.offlineCached ? "active" : ""}" id="btnNowOffline" type="button" title="${escapeHtml(tr.offlineCached ? t("offlineSavedBtn") : t("offlineSaveBtn"))}">
                  <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><polyline points="7 10 12 15 17 10"/><line x1="12" y1="15" x2="12" y2="3"/></svg>
                </button>
                <button class="icon-btn deck-tool-btn" id="btnNowExport" type="button" title="${escapeHtml(t("exportBtn"))}">
                  <svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><polyline points="17 8 12 3 7 8"/><line x1="12" y1="3" x2="12" y2="15"/></svg>
                </button>
                <button class="icon-btn deck-tool-btn btn-dislike ${state.dislikedTracks.has(tr.id) ? "active" : ""}" id="btnNowDislike" type="button" title="${escapeHtml(t("dislikeTrack"))}">
                  ${dislikeHeartSvg(16)}
                </button>
                ${tr.permalinkUrl ? `<button class="icon-btn deck-tool-btn" id="btnNowCopyLink" type="button" title="${escapeHtml(t("copyLink"))}">${LINK_SVG}</button>` : ""}
                ${tr.permalinkUrl ? `<button class="icon-btn deck-tool-btn" id="btnNowExt" type="button" title="${escapeHtml(t("openInBrowser"))}"><svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><path d="M18 13v6a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2h6"/><polyline points="15 3 21 3 21 9"/><line x1="10" y1="14" x2="21" y2="3"/></svg></button>` : ""}
              </div>
            </div>

          <div class="now-main-col">
            <section class="now-spectrum-panel">
              <div class="spectrum-stage">
                <button class="spectrum-chain-btn spectrum-chain-icon ${isDspModified() ? "active" : ""}" id="nowSpectrumChainBtn" type="button" title="${escapeHtml(t("dspTitle"))}" aria-label="${escapeHtml(t("dspTitle"))}"><svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round"><line x1="4" y1="6" x2="20" y2="6"/><line x1="4" y1="12" x2="20" y2="12"/><line x1="4" y1="18" x2="20" y2="18"/><circle cx="9" cy="6" r="2" fill="currentColor" stroke="none"/><circle cx="15" cy="12" r="2" fill="currentColor" stroke="none"/><circle cx="8" cy="18" r="2" fill="currentColor" stroke="none"/></svg></button>
                <canvas id="nowSpectrumCanvas" height="196"></canvas>
                ${pinnedComments.length > 0 ? `
                <div class="comment-timeline-pins" id="nowCommentPins">
                  ${pinnedComments.map((c) => {
                    const pct = Math.min(99, Math.max(1, (Number(c.timestampMs || 0) / durMs) * 100));
                    return `<button class="comment-pin" data-ts-ms="${c.timestampMs}" style="left:${pct.toFixed(2)}%" type="button" title="${escapeHtml(`${formatTime((c.timestampMs || 0) / 1000)} · ${c.username}: ${c.body}`)}"></button>`;
                  }).join("")}
                </div>` : ""}
              </div>
            </section>

            ${renderLyricsPanelHtml()}

            ${(descText || tags.length > 0) ? `
            <section class="now-desc-panel">
              <div class="section-head">
                <div class="section-head-left">
                  <h2 class="section-title">${escapeHtml(t("trackDescTitle"))}</h2>
                  ${createdDate ? `<span class="section-meta">${escapeHtml(createdDate)}</span>` : ""}
                </div>
              </div>
              ${descText
                ? `<p class="now-desc-text${state.descExpanded ? "" : " is-clamped"}" id="nowDescText">${formatRichTextHtml(descText)}</p>
                   <button class="btn-desc-toggle hidden" id="btnToggleDesc" type="button">${escapeHtml(state.descExpanded ? t("showLess") : t("readMore"))}</button>`
                : ""}
              ${tags.length > 0
                ? `<div class="now-tags-row">${tags.map((tg) => `<span class="now-tag-chip">#${escapeHtml(tg)}</span>`).join("")}</div>`
                : ""}
            </section>
            ` : ""}

            <section class="now-list-section">
              <div class="now-tab-head">
                <div class="now-tabs">
                  <button class="now-tab-btn ${tab === "related" ? "active" : ""}" data-now-tab="related" type="button">
                    ${escapeHtml(t("relatedTab"))} <span class="mono-count">${state.related.tracks.length}</span>
                  </button>
                  <button class="now-tab-btn ${tab === "comments" ? "active" : ""}" data-now-tab="comments" type="button">
                    ${escapeHtml(t("commentsTab"))} <span class="mono-count">${formatNumber(commentCountLabel)}</span>
                  </button>
                </div>
                ${tab === "related" && state.related.tracks.length > 0
                  ? `<button class="btn-ghost btn-compact" id="btnPlayRelatedMix" type="button">${escapeHtml(t("playMix"))}</button>`
                  : ""}
              </div>
              ${tab === "related"
                ? (state.related.loading
                    ? renderTrackSkeletons(6)
                    : (state.related.tracks.length > 0
                        ? renderTrackList(state.related.tracks, "nowRelatedList")
                        : `<p class="panel-empty-hint">${escapeHtml(t("noResults"))}</p>`))
                : `
                  ${state.user ? `
                    <form class="comment-compose" id="commentComposeForm">
                      <input id="commentComposeInput" class="text-input" type="text" maxlength="500" autocomplete="off" placeholder="${escapeHtml(t("commentPlaceholder"))}" />
                      <button class="btn-primary btn-compact" id="btnSubmitComment" type="submit">${escapeHtml(t("commentPostBtn"))} · <span id="commentLiveTimecode" class="mono-count">${formatTime(curPosMs / 1000)}</span></button>
                    </form>
                  ` : `<div class="field-hint" style="margin-bottom:12px">${escapeHtml(t("commentSignInHint"))}</div>`}
                  ${commentsObj.loading && comments.length === 0
                    ? `<div class="skeleton-grid">${"<div class='skeleton-card'></div>".repeat(2)}</div>`
                    : (commentsObj.error && comments.length === 0
                        ? `<p class="panel-empty-hint">${escapeHtml(t("commentsError"))}</p>`
                        : (comments.length === 0
                            ? `<p class="panel-empty-hint">${escapeHtml(t("emptyComments"))}</p>`
                            : `<div class="comment-list" id="nowCommentList">
                                ${comments.map((c) => {
                                  const initials = escapeHtml((c.username || "SC").slice(0, 2).toUpperCase());
                                  const cDate = formatShortDate(c.createdAt);
                                  const hasTs = Number.isFinite(c.timestampMs) && c.timestampMs >= 0;
                                  const isOwnComment = Boolean(state.user && c.userId === state.user.id && c.id > 0);
                                  return `
                                    <div class="comment-item">
                                      <div class="comment-avatar-wrap">
                                        <span>${initials}</span>
                                        ${imgTag(c.avatarUrl, "comment-avatar")}
                                      </div>
                                      <div class="comment-body-col">
                                        <div class="comment-head">
                                          <div class="comment-head-left">
                                            <button class="comment-author-btn" data-comment-artist="${c.userId}" type="button">${escapeHtml(c.username || "SoundCloud")}</button>
                                            ${hasTs ? `<button class="comment-time-chip" data-seek-ms="${c.timestampMs}" type="button">${formatTime(c.timestampMs / 1000)}</button>` : ""}
                                          </div>
                                          ${cDate ? `<span class="comment-date">${escapeHtml(cDate)}</span>` : ""}
                                          ${isOwnComment ? `<button class="comment-del-btn" data-comment-del="${c.id}" type="button">${escapeHtml(t("deleteComment"))}</button>` : ""}
                                        </div>
                                        <p class="comment-text">${escapeHtml(c.body)}</p>
                                      </div>
                                    </div>
                                  `;
                                }).join("")}
                              </div>
                              ${commentsObj.nextHref ? `<div class="load-more-row"><button class="btn-secondary btn-compact" id="btnLoadMoreComments" type="button">${escapeHtml(t("loadMore"))}</button></div>` : ""}`))}
                `}
            </section>
          </div>
        </div>
        </div>
      </div>`;
      root.innerHTML = html;
      document.getElementById("btnNowArtist").addEventListener("click", () => openArtist(tr.artistId));
      const nowFollowBtn = document.getElementById("btnNowFollow");
      if (nowFollowBtn) {
        nowFollowBtn.addEventListener("click", () => {
          send("toggleFollow", { artistId: tr.artistId, follow: !isArtistFollowed(tr.artistId) });
        });
      }
      document.getElementById("btnNowStation").addEventListener("click", () => send("startStation", { trackId: tr.id }));
      const nowMixLabBtn = document.getElementById("btnNowMixLab");
      if (nowMixLabBtn) nowMixLabBtn.addEventListener("click", () => startSeedMixFromTrack(tr));
      document.getElementById("btnNowLike").addEventListener("click", () => requestToggleLike(tr.id, !trackIdLikedState(tr.id)));
      const nowAddPlBtn = document.getElementById("btnNowAddPl");
      if (nowAddPlBtn) {
        nowAddPlBtn.addEventListener("click", () => openPlaylistModal(tr));
      }
      const nowRepostBtn = document.getElementById("btnNowRepost");
      if (nowRepostBtn) {
        nowRepostBtn.addEventListener("click", () => {
          send("toggleRepost", { trackId: tr.id, repost: !isTrackReposted(tr) });
        });
      }
      const nowOfflineBtn = document.getElementById("btnNowOffline");
      if (nowOfflineBtn) {
        nowOfflineBtn.addEventListener("click", () => {
          if (tr.offlineCached) send("removeOffline", { trackId: tr.id });
          else send("saveOffline", { trackId: tr.id });
        });
      }
      const nowExportBtn = document.getElementById("btnNowExport");
      if (nowExportBtn) {
        nowExportBtn.addEventListener("click", () => send("exportTrack", { trackId: tr.id }));
      }
      const nowDislikeBtn = document.getElementById("btnNowDislike");
      if (nowDislikeBtn) {
        nowDislikeBtn.addEventListener("click", () => {
          const nextDisliked = !state.dislikedTracks.has(tr.id);
          send("dislikeTrack", { trackId: tr.id, disliked: nextDisliked });
        });
      }
      const copyBtn = document.getElementById("btnNowCopyLink");
      if (copyBtn) copyBtn.addEventListener("click", () => copyTrackLink(tr));
      const ext = document.getElementById("btnNowExt");
      if (ext) ext.addEventListener("click", () => send("openExternal", { url: tr.permalinkUrl }));
      document.getElementById("nowSpectrumChainBtn").addEventListener("click", (e) => {
        e.stopPropagation();
        document.getElementById("dspPopover").classList.toggle("hidden");
      });
      const descEl = document.getElementById("nowDescText");
      const toggleDescBtn = document.getElementById("btnToggleDesc");
      if (descEl) {
        descEl.querySelectorAll("[data-ext-url]").forEach((lnk) => {
          lnk.addEventListener("click", () => send("openExternal", { url: lnk.dataset.extUrl }));
        });
        if (toggleDescBtn) {
          const updateDescClampUi = () => {
            if (state.descExpanded) {
              toggleDescBtn.classList.remove("hidden");
              toggleDescBtn.textContent = t("showLess");
            } else {
              const needsClamp = descEl.scrollHeight > descEl.clientHeight + 2;
              toggleDescBtn.classList.toggle("hidden", !needsClamp);
              toggleDescBtn.textContent = t("readMore");
            }
          };
          updateDescClampUi();
          requestAnimationFrame(updateDescClampUi);
          toggleDescBtn.addEventListener("click", () => {
            state.descExpanded = !state.descExpanded;
            descEl.classList.toggle("is-clamped", !state.descExpanded);
            toggleDescBtn.textContent = state.descExpanded ? t("showLess") : t("readMore");
          });
        }
      }
      const mixBtn = document.getElementById("btnPlayRelatedMix");
      if (mixBtn) {
        mixBtn.addEventListener("click", () => {
          playTracks(state.related.tracks, 0, {
            kind: "station",
            id: tr.id,
            urn: "",
            title: tr.title,
            permalinkUrl: tr.permalinkUrl || "",
          });
        });
      }
      root.querySelectorAll("[data-now-tab]").forEach((btn) => {
        btn.addEventListener("click", () => {
          state.nowTab = btn.dataset.nowTab;
          if (state.nowTab === "comments" && state.comments.trackId !== tr.id) {
            state.comments = { trackId: tr.id, items: [], nextHref: "", loading: true, error: "" };
            send("loadComments", { trackId: tr.id });
          }
          renderMain();
        });
      });
      root.querySelectorAll(".comment-pin[data-ts-ms]").forEach((pin) => {
        pin.addEventListener("click", () => {
          send("seek", { seconds: Math.max(0, Number(pin.dataset.tsMs || 0) / 1000) });
          if (state.nowTab !== "comments") {
            state.nowTab = "comments";
            renderMain();
          }
        });
      });
      root.querySelectorAll("[data-comment-artist]").forEach((btn) => {
        btn.addEventListener("click", () => {
          const uid = Number(btn.dataset.commentArtist);
          if (uid > 0) openArtist(uid);
        });
      });
      root.querySelectorAll("[data-seek-ms]").forEach((btn) => {
        btn.addEventListener("click", () => send("seek", { seconds: Math.max(0, Number(btn.dataset.seekMs || 0) / 1000) }));
      });
      root.querySelectorAll("[data-comment-del]").forEach((btn) => {
        btn.addEventListener("click", () => {
          const cid = Number(btn.dataset.commentDel);
          if (cid > 0) send("deleteComment", { trackId: tr.id, commentId: cid });
        });
      });
      const moreComments = document.getElementById("btnLoadMoreComments");
      if (moreComments) {
        moreComments.addEventListener("click", () => {
          moreComments.disabled = true;
          send("loadComments", { trackId: tr.id, nextHref: commentsObj.nextHref });
        });
      }
      const cForm = document.getElementById("commentComposeForm");
      if (cForm) {
        cForm.addEventListener("submit", (e) => {
          e.preventDefault();
          const inp = document.getElementById("commentComposeInput");
          const body = inp.value.trim();
          if (!body) return;
          const tsMs = Math.max(0, Math.round((state.progress.positionSec || 0) * 1000));
          inp.value = "";
          send("postComment", { trackId: tr.id, body, timestampMs: tsMs });
        });
      }
      drawSpectrum();
      scheduleSpectrumDraw();
      bindLyricsPanel();
      updateLyricsHighlight(true, true);
      bindTrackListEvents(document.getElementById("nowRelatedList"), state.related.tracks);
      return;
    }

    if (state.view === "wave") {
      const waveActive = Boolean(state.playbackContext && state.playbackContext.kind === "wave");
      const playingNow = isAudioActivelyPlaying();
      const showWavePause = waveActive && playingNow;
      const waveBtnLabel = waveActive ? (playingNow ? t("pausePlayback") : t("continuePlayback")) : t("startWaveBtn");
      const basisSubKey =
        (state.wave.basis === "likes" || state.wave.basis === "likes_history") ? "waveBasisLikes" :
        state.wave.basis === "history" ? "waveBasisHistory" :
        state.wave.basis === "following" ? "waveBasisFollowing" :
        state.wave.basis === "mixes" ? "waveBasisMixes" : "waveBasisCharts";

      html += `
        <div class="page-header">
          <h1 class="page-title">${escapeHtml(t("waveTab"))}</h1>
          <div class="page-actions"><button class="btn-secondary btn-compact" id="btnRefreshWave" type="button" ${state.wave.loading ? "disabled" : ""}>${REFRESH_SVG}<span>${escapeHtml(state.wave.loading ? t("refreshing") : t("refresh"))}</span></button></div>
        </div>
      `;

      const tp = state.tasteProfile || {};
      const tasteArtists = (state.wave.tasteArtists && state.wave.tasteArtists.length > 0) ? state.wave.tasteArtists : (tp.artists || []);
      const tasteGenres = (state.wave.tasteGenres && state.wave.tasteGenres.length > 0) ? state.wave.tasteGenres : (tp.genres || []);
      const tasteTokens = [
        ...tasteArtists.slice(0, 4).map((a) => escapeHtml(a)),
        ...tasteGenres.slice(0, 3).map((g) => `#${escapeHtml(g)}`),
      ];
      const syncTimeStr = tp.updatedAtSec
        ? new Date(Number(tp.updatedAtSec) * 1000).toLocaleTimeString(state.lang === "ru" ? "ru-RU" : "en-US", { hour: "2-digit", minute: "2-digit" })
        : "—";
      const tasteChipsHtml = tasteTokens.length > 0
        ? `<div class="wave-taste-row"><span class="wave-taste-label">${escapeHtml(t("tasteBasedOn"))}</span><span class="wave-taste-items">${tasteTokens.map((tok) => `<span class="wave-taste-item">${tok}</span>`).join(`<span class="wave-taste-sep">·</span>`)}</span></div>`
        : "";
      const syncMetaHtml = `<div class="wave-taste-meta"><span>${escapeHtml(t("tasteSyncFmt").replace("{time}", syncTimeStr))}</span><button class="btn-ghost btn-compact" id="btnSyncTasteNow" type="button">${escapeHtml(t("tasteSyncBtn"))}</button></div>`;
      html += `
        <section class="wave-banner ${waveActive ? "is-playing" : ""}" id="waveBanner">
          <div class="wave-copy">
            <div class="wave-kicker">
              <span class="wave-live-dot"></span>
              <span id="waveKickerText">${escapeHtml(waveActive ? t("wavePlayingTag") : t("waveKicker"))}</span>
            </div>
            <p class="wave-sub">${escapeHtml(t(basisSubKey))}</p>
            ${tasteChipsHtml}
            ${syncMetaHtml}
          </div>
          <div class="wave-controls">
            <button class="btn-accent" id="btnStartWave" type="button">
              ${showWavePause ? PAUSE_SVG : PLAY_SVG}<span>${escapeHtml(waveBtnLabel)}</span>
            </button>
          </div>
        </section>
      `;
      if (state.wave.loading && state.wave.tracks.length === 0) {
        html += renderTrackSkeletons(7);
      } else if (state.wave.error && state.wave.tracks.length === 0) {
        html += renderStudioEmpty(
          "wave",
          t("waveErrorTitle"),
          state.wave.error,
          `<button class="btn-accent" id="btnRetryWave" type="button">${escapeHtml(t("retry"))}</button>`
        );
      } else if (state.wave.tracks.length === 0) {
        html += renderStudioEmpty(
          "wave",
          t("waveTitle"),
          t("waveEmpty"),
          `<button class="btn-secondary" id="btnRetryWave" type="button">${escapeHtml(t("refresh"))}</button>`
        );
      } else {
        html += renderTrackList(state.wave.tracks, "waveTrackList", false, { showDislike: true });
        html += `<div class="load-more-row"><button class="btn-secondary" id="btnLoadMoreWave" type="button" ${state.wave.loading ? "disabled" : ""}>${escapeHtml(state.wave.loading ? t("refreshing") : t("loadMore"))}</button></div>`;
      }
      html += "</div>";
      root.innerHTML = html;

      const refreshWaveFn = () => {
        const prevIds = (state.wave.tracks || []).map((tr) => tr.id).filter(Boolean);
        state.wave.tracks = [];
        state.wave.loading = true;
        state.wave.error = "";
        state.tasteDirty = false;
        renderMain();
        send("loadWave", {
          append: false,
          forceRefresh: true,
          seedTrackId: state.nowPlaying ? state.nowPlaying.id : 0,
          excludeIds: prevIds,
        });
      };

      const btnRefWave = document.getElementById("btnRefreshWave");
      if (btnRefWave) btnRefWave.addEventListener("click", refreshWaveFn);
      const btnRetryWave = document.getElementById("btnRetryWave");
      if (btnRetryWave) btnRetryWave.addEventListener("click", refreshWaveFn);

      const btnStartWave = document.getElementById("btnStartWave");
      if (btnStartWave) {
        btnStartWave.addEventListener("click", () => {
          if (state.playbackContext && state.playbackContext.kind === "wave") {
            send("togglePlayPause");
          } else if (state.wave.tracks.length > 0) {
            playTracks(state.wave.tracks, 0, { kind: "wave", id: 0, urn: "", title: t("waveTitle"), permalinkUrl: "" });
          } else {
            state.wave.loading = true;
            renderMain();
            send("startWave", { seedTrackId: state.nowPlaying ? state.nowPlaying.id : 0 });
          }
        });
      }
      const btnSyncTaste = document.getElementById("btnSyncTasteNow");
      if (btnSyncTaste) {
        btnSyncTaste.addEventListener("click", () => {
          send("syncTasteProfile");
          refreshWaveFn();
        });
      }

      bindTrackListEvents(document.getElementById("waveTrackList"), state.wave.tracks, { kind: "wave", id: 0, urn: "", title: t("waveTitle"), permalinkUrl: "" });
      const moreWave = document.getElementById("btnLoadMoreWave");
      if (moreWave) {
        moreWave.addEventListener("click", () => {
          state.wave.loading = true;
          moreWave.disabled = true;
          moreWave.textContent = t("refreshing");
          send("loadWave", { append: true, seedTrackId: state.nowPlaying ? state.nowPlaying.id : 0 });
        });
      }
      return;
    }

    if (state.view === "stream") {
      html += `
        <div class="page-header">
          <h1 class="page-title">${escapeHtml(t("followingTab"))}</h1>
          ${state.user ? `<div class="page-actions"><button class="btn-secondary btn-compact" id="btnRefreshStream" type="button" ${state.stream.loading ? "disabled" : ""}>${REFRESH_SVG}<span>${escapeHtml(state.stream.loading ? t("refreshing") : t("refresh"))}</span></button></div>` : ""}
        </div>
      `;

      if (!state.user) {
        html += renderAuthPrompt(t("authNeededStream"));
      } else if (state.stream.loading && state.stream.tracks.length === 0 && state.stream.playlists.length === 0) {
        html += renderTrackSkeletons(7);
      } else if (state.stream.error && state.stream.tracks.length === 0 && state.stream.playlists.length === 0) {
        html += renderStudioEmpty(
          "wave",
          t("streamErrorTitle"),
          state.stream.error,
          `<button class="btn-accent" id="btnRetryStream" type="button">${escapeHtml(t("retry"))}</button>`
        );
      } else if (state.stream.tracks.length === 0 && state.stream.playlists.length === 0) {
        html += renderStudioEmpty(
          "wave",
          t("followingTab"),
          t("emptyStream"),
          `<button class="btn-accent" id="btnSwitchToWaveEmpty" type="button">${PLAY_SVG}<span>${escapeHtml(t("openWaveBtn"))}</span></button>
           <button class="btn-secondary" id="btnRetryStream" type="button">${escapeHtml(t("refresh"))}</button>`
        );
      } else {
        const summaryText = t("streamSummaryFmt")
          .replace("{tracks}", String(state.stream.tracks.length))
          .replace("{playlists}", String(state.stream.playlists.length));
        html += `<div class="stream-summary-bar"><span>${escapeHtml(summaryText)}</span></div>`;
        if (state.stream.playlists.length > 0) {
          html += `
            <section class="section">
              <div class="section-head">
                <div class="section-head-left">
                  <h2 class="section-title">${escapeHtml(t("streamPlaylistsTitle"))}</h2>
                  <span class="section-meta">${state.stream.playlists.length}</span>
                </div>
              </div>
              <div id="streamPlaylistsGrid">${renderPlaylistCardsMarkup(state.stream.playlists, "mix-shelf")}</div>
            </section>
          `;
        }
        if (state.stream.tracks.length > 0) {
          html += renderTrackList(state.stream.tracks, "streamTrackList");
        }
        if (state.stream.nextHref) {
          html += `<div class="load-more-row"><button class="btn-secondary" id="btnLoadMoreStream" type="button">${escapeHtml(t("loadMore"))}</button></div>`;
        }
      }
      html += "</div>";
      root.innerHTML = html;
      bindAuthPrompt(root);

      const refreshStreamFn = () => {
        if (!state.user) return;
        state.stream.tracks = [];
        state.stream.playlists = [];
        state.stream.nextHref = "";
        state.stream.loading = true;
        state.stream.error = "";
        renderMain();
        send("loadStream", { forceRefresh: true });
      };

      const btnRefStream = document.getElementById("btnRefreshStream");
      if (btnRefStream) btnRefStream.addEventListener("click", refreshStreamFn);
      const btnRetryStream = document.getElementById("btnRetryStream");
      if (btnRetryStream) btnRetryStream.addEventListener("click", refreshStreamFn);
      const btnSwWave = document.getElementById("btnSwitchToWaveEmpty");
      if (btnSwWave) btnSwWave.addEventListener("click", () => navigateTo("wave"));

      bindPlaylistGridEvents(document.getElementById("streamPlaylistsGrid"), state.stream.playlists);
      bindTrackListEvents(document.getElementById("streamTrackList"), state.stream.tracks, { kind: "stream", id: 0, urn: "", title: t("stream"), permalinkUrl: "" });
      const more = document.getElementById("btnLoadMoreStream");
      if (more) more.addEventListener("click", () => {
        more.disabled = true;
        send("loadStream", { nextHref: state.stream.nextHref });
      });
      return;
    }

    if (state.view === "likes") {
      const tracks = state.likes.tracks || [];
      const visible = filterTracksByQuery(tracks, state.filters.likes);
      const likesCtx = { kind: "likes", id: 0, urn: "", title: t("likes"), permalinkUrl: "" };
      html += renderCollectionTabsHtml("likes");
      if (!state.user || (state.likes.loading && tracks.length === 0) || tracks.length === 0) {
        html += `
          <div class="page-header">
            <div class="page-header-meta">
              <h1 class="page-title">${escapeHtml(t("likes"))}</h1>
            </div>
          </div>
        `;
      } else {
        html += renderCollectionHero({
          title: t("likes"),
          kicker: t("navCollection"),
          tracks,
          fallbackKind: "playlists",
          actionHtml: `
            <button class="btn-accent" id="btnPlayLikesAll" type="button">${PLAY_SVG}<span>${escapeHtml(t("playAll"))}</span></button>
            <button class="btn-secondary" id="btnShuffleLikes" type="button">${escapeHtml(t("shufflePlay"))}</button>
          `,
        });
      }
      if (!state.user) {
        html += renderAuthPrompt(t("authNeededLikes"));
      } else if (state.likes.loading && tracks.length === 0) {
        html += renderTrackSkeletons(8);
      } else if (tracks.length === 0) {
        html += renderStudioEmpty(
          "playlists",
          t("likes"),
          t("emptyPlaylists"),
          `<button class="btn-accent" id="btnLikesGoDiscover" type="button">${escapeHtml(t("openDiscoverBtn"))}</button>`
        );
      } else {
        const qLikes = state.filters.likes || "";
        html += `
          <div class="collection-filter-bar">
            <span class="section-meta">${escapeHtml(formatTrackCount(visible.length))}</span>
            <div class="list-filter-box">
              <svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><circle cx="11" cy="11" r="8"/><line x1="21" y1="21" x2="16.65" y2="16.65"/></svg>
              <input id="filterLikesInput" class="list-filter-input" type="search" autocomplete="off" spellcheck="false" value="${escapeHtml(qLikes)}" placeholder="${escapeHtml(t("filterPlaceholder"))}" />
            </div>
          </div>
        `;
        html += `<div id="likesTrackListWrap">${visible.length ? renderTrackList(visible, "likesTrackList") : `<p class="panel-empty-hint">${escapeHtml(t("noFilteredTracks"))}</p>`}</div>`;
        if (state.likes.nextHref) {
          html += `<div class="load-more-row"><button class="btn-secondary" id="btnLoadMoreLikes" type="button">${escapeHtml(t("loadMore"))}</button></div>`;
        }
      }
      html += "</div>";
      root.innerHTML = html;
      bindCollectionTabEvents(root);
      bindAuthPrompt(root);
      const gd = document.getElementById("btnLikesGoDiscover");
      if (gd) gd.addEventListener("click", () => navigateTo("discover"));
      mountCollectionControls({
        filterKey: "likes",
        inputId: "filterLikesInput",
        wrapId: "likesTrackListWrap",
        listId: "likesTrackList",
        playAllId: "btnPlayLikesAll",
        shuffleId: "btnShuffleLikes",
        tracks,
        ctx: likesCtx,
      });
      const more = document.getElementById("btnLoadMoreLikes");
      if (more) more.addEventListener("click", () => send("loadLikes", { nextHref: state.likes.nextHref }));
      return;
    }

    if (state.view === "library") {
      const pls = state.library.playlists || [];
      html += renderCollectionTabsHtml("library");
      html += `
        <div class="page-header">
          <div class="page-header-meta">
            <h1 class="page-title">${escapeHtml(t("library"))}</h1>
            ${pls.length ? `<span class="section-meta">${pls.length}</span>` : ""}
          </div>
          ${state.user ? `<div class="page-actions"><button class="btn-accent btn-compact" id="btnNewPlaylistPage" type="button">+ ${escapeHtml(t("newPlaylistBtn"))}</button></div>` : ""}
        </div>
      `;
      if (!state.user) {
        html += renderAuthPrompt(t("authNeededLibrary"));
      } else if (state.library.loading) {
        html += `<div class="skeleton-grid">${"<div class='skeleton-card'></div>".repeat(6)}</div>`;
      } else if (pls.length === 0) {
        html += renderStudioEmpty(
          "playlists",
          t("library"),
          t("emptyPlaylists"),
          `<button class="btn-accent" id="btnCreatePlaylist" type="button">+ ${escapeHtml(t("newPlaylistBtn"))}</button>`
        );
      } else {
        html += renderPlaylistCardsMarkup(pls, "card-grid");
      }
      html += "</div>";
      root.innerHTML = html;
      bindCollectionTabEvents(root);
      const newPlBtn = document.getElementById("btnNewPlaylistPage");
      if (newPlBtn) newPlBtn.addEventListener("click", () => openPlaylistModal(null));
      bindAuthPrompt(root);
      const createBtn = document.getElementById("btnCreatePlaylist");
      if (createBtn) createBtn.addEventListener("click", () => openPlaylistModal(null));
      bindPlaylistGridEvents(root, pls);
      return;
    }

    if (state.view === "history") {
      const tracks = state.history.tracks || [];
      const visible = filterTracksByQuery(tracks, state.filters.history);
      const histCtx = { kind: "history", id: 0, urn: "", title: t("history"), permalinkUrl: "" };
      const clearBtnHtml = tracks.length
        ? `<button class="btn-secondary btn-compact" id="btnClearHistory" type="button">${escapeHtml(t("clearHistory"))}</button>`
        : "";
      html += renderCollectionTabsHtml("history");
      const historyHeroActions = `
        <button class="btn-accent" id="btnPlayHistoryAll" type="button">${PLAY_SVG}<span>${escapeHtml(t("playAll"))}</span></button>
        <button class="btn-secondary" id="btnShuffleHistory" type="button">${escapeHtml(t("shufflePlay"))}</button>
        ${clearBtnHtml}
      `;
      if ((state.history.loading && tracks.length === 0) || tracks.length === 0) {
        html += `
          <div class="page-header">
            <div class="page-header-meta">
              <h1 class="page-title">${escapeHtml(t("history"))}</h1>
            </div>
          </div>
        `;
      } else {
        html += renderCollectionHero({
          title: t("history"),
          kicker: t("navCollection"),
          tracks,
          fallbackKind: "history",
          actionHtml: historyHeroActions,
        });
      }
      if (state.history.loading && tracks.length === 0) {
        html += renderTrackSkeletons(7);
      } else if (tracks.length === 0) {
        html += renderStudioEmpty(
          "history",
          t("history"),
          t("emptyHistory"),
          `<button class="btn-accent" id="btnHistoryGoWave" type="button">${PLAY_SVG}<span>${escapeHtml(t("openWaveBtn"))}</span></button>
           <button class="btn-secondary" id="btnHistoryGoDiscover" type="button">${escapeHtml(t("openDiscoverBtn"))}</button>`
        );
      } else {
        const qHist = state.filters.history || "";
        html += `
          <div class="collection-filter-bar">
            <span class="section-meta">${escapeHtml(formatTrackCount(visible.length))}</span>
            <div class="list-filter-box">
              <svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><circle cx="11" cy="11" r="8"/><line x1="21" y1="21" x2="16.65" y2="16.65"/></svg>
              <input id="filterHistoryInput" class="list-filter-input" type="search" autocomplete="off" spellcheck="false" value="${escapeHtml(qHist)}" placeholder="${escapeHtml(t("filterPlaceholder"))}" />
            </div>
          </div>
        `;
        html += `<div id="historyTrackListWrap">${visible.length ? renderTrackList(visible, "historyTrackList") : `<p class="panel-empty-hint">${escapeHtml(t("noFilteredTracks"))}</p>`}</div>`;
      }
      html += "</div>";
      root.innerHTML = html;
      bindCollectionTabEvents(root);
      const clr = document.getElementById("btnClearHistory");
      if (clr) clr.addEventListener("click", () => send("clearHistory"));
      const hWave = document.getElementById("btnHistoryGoWave");
      if (hWave) hWave.addEventListener("click", () => navigateTo("wave"));
      const hDisc = document.getElementById("btnHistoryGoDiscover");
      if (hDisc) hDisc.addEventListener("click", () => navigateTo("discover"));
      mountCollectionControls({
        filterKey: "history",
        inputId: "filterHistoryInput",
        wrapId: "historyTrackListWrap",
        listId: "historyTrackList",
        playAllId: "btnPlayHistoryAll",
        shuffleId: "btnShuffleHistory",
        tracks,
        ctx: histCtx,
      });
      return;
    }

    if (state.view === "offline") {
      const tracks = state.offline.tracks || [];
      const visible = filterTracksByQuery(tracks, state.filters.offline);
      const offCtx = { kind: "offline", id: 0, urn: "local:offline", title: t("offlineNav"), permalinkUrl: "" };
      html += renderCollectionTabsHtml("offline");
      if ((state.offline.loading && tracks.length === 0) || tracks.length === 0) {
        html += `
          <div class="page-header">
            <div class="page-header-meta">
              <h1 class="page-title">${escapeHtml(t("offlineNav"))}</h1>
            </div>
          </div>
        `;
      } else {
        html += renderCollectionHero({
          title: t("offlineNav"),
          kicker: t("navCollection"),
          tracks,
          fallbackKind: "offline",
          extraMeta: `${formatBytes(state.offline.totalBytes || 0)} ${t("offlineDiskWord")}`,
          actionHtml: `
            <button class="btn-accent" id="btnPlayOfflineAll" type="button">${PLAY_SVG}<span>${escapeHtml(t("playAll"))}</span></button>
            <button class="btn-secondary" id="btnShuffleOffline" type="button">${escapeHtml(t("shufflePlay"))}</button>
          `,
        });
      }
      if (state.offline.loading && tracks.length === 0) {
        html += renderTrackSkeletons(7);
      } else if (tracks.length === 0) {
        html += renderStudioEmpty(
          "offline",
          t("emptyOffline"),
          t("emptyOfflineHint"),
          `<button class="btn-accent" id="btnOfflineGoLikes" type="button">${escapeHtml(t("openLikesBtn"))}</button>
           <button class="btn-secondary" id="btnOfflineGoDiscover" type="button">${escapeHtml(t("openDiscoverBtn"))}</button>`
        );
      } else {
        const qOff = state.filters.offline || "";
        html += `
          <div class="collection-filter-bar">
            <span class="section-meta">${escapeHtml(formatTrackCount(visible.length))}</span>
            <div class="list-filter-box">
              <svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><circle cx="11" cy="11" r="8"/><line x1="21" y1="21" x2="16.65" y2="16.65"/></svg>
              <input id="filterOfflineInput" class="list-filter-input" type="search" autocomplete="off" spellcheck="false" value="${escapeHtml(qOff)}" placeholder="${escapeHtml(t("filterPlaceholder"))}" />
            </div>
          </div>
        `;
        html += `<div id="offlineTrackListWrap">${visible.length ? renderTrackList(visible, "offlineTrackList", false, { showExport: true }) : `<p class="panel-empty-hint">${escapeHtml(t("noFilteredTracks"))}</p>`}</div>`;
      }
      html += "</div>";
      root.innerHTML = html;
      bindCollectionTabEvents(root);
      const oLikes = document.getElementById("btnOfflineGoLikes");
      if (oLikes) oLikes.addEventListener("click", () => navigateTo("likes"));
      const oDisc = document.getElementById("btnOfflineGoDiscover");
      if (oDisc) oDisc.addEventListener("click", () => navigateTo("discover"));
      mountCollectionControls({
        filterKey: "offline",
        inputId: "filterOfflineInput",
        wrapId: "offlineTrackListWrap",
        listId: "offlineTrackList",
        playAllId: "btnPlayOfflineAll",
        shuffleId: "btnShuffleOffline",
        tracks,
        ctx: offCtx,
        opts: { showExport: true },
      });
      return;
    }

    if (state.view === "stats") {
      const st = state.stats;
      const maxTrPlays = Math.max(1, ...((st.topTracks || []).map((x) => x.playCount || 0)));
      const maxArPlays = Math.max(1, ...((st.topArtists || []).map((x) => x.playCount || 0)));
      const maxMxPlays = Math.max(1, ...((st.topMixes || []).map((x) => x.playCount || 0)));
      html += renderCollectionTabsHtml("stats");
      html += `
        <div class="page-header">
          <h1 class="page-title">${escapeHtml(t("statsNav"))}</h1>
          ${st.totalPlays > 0 ? `<button class="btn-secondary btn-compact" id="btnClearStats" type="button">${escapeHtml(t("statsClearBtn"))}</button>` : ""}
        </div>
      `;
      if (state.stats.loading && st.totalPlays === 0) {
        html += renderTrackSkeletons(5);
      } else if (st.totalPlays === 0) {
        html += renderStudioEmpty(
          "stats",
          t("statsNav"),
          t("emptyStats"),
          `<button class="btn-accent" id="btnStatsGoDiscover" type="button">${escapeHtml(t("openDiscoverBtn"))}</button>`
        );
      } else {
        html += `
          <div class="stats-summary-strip">
            <div class="stats-metric-col">
              <div class="stats-metric-label">${escapeHtml(t("statsTotalPlays"))}</div>
              <div class="stats-metric-value">${formatNumber(st.totalPlays)}</div>
            </div>
            <div class="stats-metric-col">
              <div class="stats-metric-label">${escapeHtml(t("statsTotalTime"))}</div>
              <div class="stats-metric-value">${escapeHtml(formatDurationVerbose(st.totalDurationMs))}</div>
            </div>
            <div class="stats-metric-col">
              <div class="stats-metric-label">${escapeHtml(t("statsUniqueLabel"))}</div>
              <div class="stats-metric-value">${formatNumber(st.uniqueTracks)} <span class="stats-slash">/</span> ${formatNumber(st.uniqueArtists)}</div>
            </div>
          </div>

          <div class="stats-split">
            <section class="stats-col">
              <div class="section-head">
                <div class="section-head-left">
                  <h2 class="section-title">${escapeHtml(t("statsTopTracks"))}</h2>
                  <span class="section-meta">${(st.topTracks || []).length}</span>
                </div>
              </div>
              <div class="stats-rank-list">
                ${(st.topTracks || []).map((tr, i) => `
                  <div class="stats-rank-row ${i === 0 ? "is-lead" : ""}" data-stat-track-idx="${i}">
                    <span class="stats-rank-idx">${i + 1}</span>
                    <div class="track-thumb-wrap">${PLACEHOLDER_DISC}${imgTag(tr.artworkUrl, "track-thumb")}</div>
                    <div class="stats-rank-info">
                      <div class="stats-rank-title">${escapeHtml(tr.title)}</div>
                      <div class="stats-rank-sub">${escapeHtml(tr.artistName)}</div>
                      <div class="stats-rank-bar-track"><div class="stats-rank-bar-fill" style="width:${Math.round(((tr.playCount || 0) / maxTrPlays) * 100)}%"></div></div>
                    </div>
                    <span class="stats-rank-count">${formatNumber(tr.playCount || 0)}</span>
                  </div>
                `).join("")}
              </div>
            </section>

            <section class="stats-col">
              <div class="section-head">
                <div class="section-head-left">
                  <h2 class="section-title">${escapeHtml(t("statsTopArtists"))}</h2>
                  <span class="section-meta">${(st.topArtists || []).length}</span>
                </div>
              </div>
              <div class="stats-rank-list" style="margin-bottom:${(st.topMixes || []).length ? "28px" : "0"}">
                ${(st.topArtists || []).map((ar, i) => `
                  <div class="stats-rank-row ${i === 0 ? "is-lead" : ""}" data-stat-artist-id="${ar.artistId}">
                    <span class="stats-rank-idx">${i + 1}</span>
                    <div class="track-thumb-wrap" style="border-radius:50%">${PLACEHOLDER_DISC}${imgTag(ar.avatarUrl, "track-thumb")}</div>
                    <div class="stats-rank-info">
                      <div class="stats-rank-title">${escapeHtml(ar.artistName)}</div>
                      <div class="stats-rank-sub">${escapeHtml(formatDurationVerbose(ar.durationMs))}</div>
                      <div class="stats-rank-bar-track"><div class="stats-rank-bar-fill" style="width:${Math.round(((ar.playCount || 0) / maxArPlays) * 100)}%"></div></div>
                    </div>
                    <span class="stats-rank-count">${formatNumber(ar.playCount || 0)}</span>
                  </div>
                `).join("")}
              </div>
              ${(st.topMixes || []).length ? `
                <div class="section-head">
                  <div class="section-head-left">
                    <h2 class="section-title">${escapeHtml(t("statsTopMixes"))}</h2>
                    <span class="section-meta">${st.topMixes.length}</span>
                  </div>
                </div>
                <div class="stats-rank-list">
                  ${st.topMixes.map((mx, i) => `
                    <div class="stats-rank-row ${i === 0 ? "is-lead" : ""}" data-stat-mix-idx="${i}">
                      <span class="stats-rank-idx">${i + 1}</span>
                      <div class="track-thumb-wrap">${PLACEHOLDER_DISC}${imgTag(mx.artworkUrl, "track-thumb")}</div>
                      <div class="stats-rank-info">
                        <div class="stats-rank-title">${escapeHtml(mx.title)}</div>
                        <div class="stats-rank-bar-track"><div class="stats-rank-bar-fill" style="width:${Math.round(((mx.playCount || 0) / maxMxPlays) * 100)}%"></div></div>
                      </div>
                      <span class="stats-rank-count">${formatNumber(mx.playCount || 0)}</span>
                    </div>
                  `).join("")}
                </div>
              ` : ""}
            </section>
          </div>
        `;
      }
      html += "</div>";
      root.innerHTML = html;
      bindCollectionTabEvents(root);
      const clr = document.getElementById("btnClearStats");
      if (clr) clr.addEventListener("click", () => send("clearStats"));
      const statsDisc = document.getElementById("btnStatsGoDiscover");
      if (statsDisc) statsDisc.addEventListener("click", () => navigateTo("discover"));
      root.querySelectorAll("[data-stat-track-idx]").forEach((row) => {
        row.addEventListener("click", () => {
          playTracks(st.topTracks, Number(row.dataset.statTrackIdx), { kind: "stats", id: 0, urn: "local:stats", title: t("statsNav"), permalinkUrl: "" });
        });
      });
      root.querySelectorAll("[data-stat-artist-id]").forEach((row) => {
        row.addEventListener("click", () => {
          const id = Number(row.dataset.statArtistId);
          if (id > 0) openArtist(id);
        });
      });
      root.querySelectorAll("[data-stat-mix-idx]").forEach((row) => {
        row.addEventListener("click", () => {
          const mx = st.topMixes[Number(row.dataset.statMixIdx)];
          if (mx) openPlaylist(mx);
        });
      });
      return;
    }

    if (state.view === "search") {
      html += `
        <div class="page-header"><h1 class="page-title">${escapeHtml(t("search"))}</h1></div>
        <div class="tab-row">
          ${["tracks", "playlists", "albums", "users"]
            .map((cat) => {
              const labelKey = cat === "users" ? "artists" : cat;
              return `<button class="tab-btn ${state.search.category === cat ? "active" : ""}" data-cat="${cat}" type="button">${escapeHtml(t(labelKey))}</button>`;
            })
            .join("")}
        </div>
      `;
      if (!state.search.query) {
        const quickGenres = ["Electronic", "Phonk", "Hip Hop", "Ambient", "Drum & Bass", "House", "Synthwave", "Indie"];
        html += renderStudioEmpty("search", t("search"), t("emptySearch"));
        html += `
          <section class="genre-shelf">
            <div class="genre-shelf-label">${escapeHtml(t("genreExploreLabel"))}</div>
            <div class="genre-pill-row">
              ${quickGenres.map((g) => `<button class="genre-pill" data-quick-genre="${escapeHtml(g)}" type="button">${escapeHtml(g)}</button>`).join("")}
            </div>
          </section>
        `;
      } else if (state.search.loading && state.search.tracks.length === 0 && state.search.playlists.length === 0 && state.search.users.length === 0) {
        html += state.search.category === "tracks"
          ? renderTrackSkeletons(7)
          : `<div class="skeleton-grid">${"<div class='skeleton-card'></div>".repeat(4)}</div>`;
      } else if (state.search.category === "tracks") {
        html += state.search.tracks.length
          ? renderTrackList(state.search.tracks, "searchTrackList")
          : renderStudioEmpty("search", state.search.query, t("noResults"));
      } else if (state.search.category === "playlists" || state.search.category === "albums") {
        html += state.search.playlists.length
          ? renderPlaylistCardsMarkup(state.search.playlists, "card-grid")
          : renderStudioEmpty("search", state.search.query, t("noResults"));
      } else if (state.search.category === "users") {
        html += state.search.users.length
          ? `<div class="card-grid">${state.search.users
              .map(
                (u, i) => `
                  <button class="media-card" data-user-idx="${i}" type="button">
                    <div class="card-art-wrap round">${PLACEHOLDER_DISC}${imgTag(u.avatarUrl, "card-art")}</div>
                    <div class="card-title">${escapeHtml(u.username)}</div>
                    <div class="card-sub">${formatNumber(u.followersCount)}</div>
                  </button>
                `
              )
              .join("")}</div>`
          : renderStudioEmpty("search", state.search.query, t("noResults"));
      }
      if (state.search.nextHref) {
        html += `<div class="load-more-row"><button class="btn-secondary" id="btnLoadMoreSearch" type="button">${escapeHtml(t("loadMore"))}</button></div>`;
      }
      html += "</div>";
      root.innerHTML = html;
      root.querySelectorAll(".tab-btn").forEach((btn) => {
        btn.addEventListener("click", () => {
          state.search.category = btn.dataset.cat;
          if (state.search.query) {
            state.search.loading = true;
            state.search.tracks = [];
            state.search.playlists = [];
            state.search.users = [];
            send("search", { query: state.search.query, category: state.search.category });
          }
          renderMain();
        });
      });
      bindTrackListEvents(document.getElementById("searchTrackList"), state.search.tracks);
      bindPlaylistGridEvents(root, state.search.playlists);
      root.querySelectorAll(".media-card[data-user-idx]").forEach((card) => {
        card.addEventListener("click", () => openArtist(state.search.users[Number(card.dataset.userIdx)].id));
      });
      root.querySelectorAll(".genre-pill[data-quick-genre]").forEach((pill) => {
        pill.addEventListener("click", () => {
          const q = pill.dataset.quickGenre;
          const inp = document.getElementById("searchInput");
          if (inp) inp.value = q;
          state.search.query = q;
          state.search.loading = true;
          state.search.tracks = [];
          state.search.playlists = [];
          state.search.users = [];
          send("search", { query: q, category: state.search.category });
          renderMain();
        });
      });
      const more = document.getElementById("btnLoadMoreSearch");
      if (more) more.addEventListener("click", () => send("search", { query: state.search.query, category: state.search.category, nextHref: state.search.nextHref }));
      return;
    }

    if (state.view === "playlist") {
      const pl = state.playlistDetail.data;
      const isOwnPlaylist = Boolean(pl && state.user && pl.creatorId === state.user.id && !pl.isMix && !pl.isAlbum);
      const isOwnedPl = Boolean(pl && state.user && !pl.isMix && !pl.isAlbum &&
        (pl.creatorId === state.user.id || (state.library.playlists || []).some((x) => x.id === pl.id && (!x.creatorId || x.creatorId === state.user.id))));
      if (pl) {
        const tracks = pl.tracks || [];
        const active = isActivePlaylistContext(pl);
        const defaultKind = isOwnedPl
          ? `${t("ownPlaylistLabel")}${pl.isPublic === false ? " · " + t("privateLabel") : ""}`
          : (pl.isMix ? t("mixLabel") : pl.isAlbum ? t("albumLabel") : t("playlistLabel"));
        html += `
          <div class="detail-hero ${active ? "is-playing" : ""}" id="playlistDetailHero" ${playlistDataAttrs(pl)} data-pl-default-kind="${escapeHtml(defaultKind)}">
            <div class="detail-cover-wrap">
              ${PLACEHOLDER_DISC}
              ${imgTag(pl.artworkUrl, "detail-cover")}
            </div>
            <div class="detail-body">
              <div class="detail-kind">${escapeHtml(active ? t("playingNowTag") : defaultKind)}</div>
              <h1 class="detail-title">${escapeHtml(cleanPlaylistTitle(pl))}</h1>
              <div class="detail-meta">${escapeHtml(playlistSubtitle(pl))}${pl.description ? " · " + escapeHtml(pl.description) : ""}</div>
              <div class="detail-actions">
                <button class="btn-accent js-pl-play" id="btnPlayPlAll" type="button" ${tracks.length ? "" : "disabled"}>${escapeHtml(active ? (isAudioActivelyPlaying() ? t("pausePlayback") : t("continuePlayback")) : t("playAll"))}</button>
                <button class="btn-secondary" id="btnShufflePl" type="button" ${tracks.length ? "" : "disabled"}>${escapeHtml(t("shufflePlay"))}</button>
                ${isOwnPlaylist ? `<button class="btn-secondary active-danger" id="btnDeletePlaylist" type="button">${escapeHtml(t("deletePlaylist"))}</button>` : ""}
                ${pl.permalinkUrl ? `<button class="btn-ghost" id="btnOpenPlExt" type="button">${escapeHtml(t("openInBrowser"))}</button>` : ""}
              </div>
            </div>
          </div>
        `;
        if (state.playlistDetail.loading && tracks.length === 0) {
          html += renderTrackSkeletons(7);
        } else {
          const visiblePl = filterTracksByQuery(tracks, state.filters.playlist);
          if (tracks.length > 5) {
            html += `
              <div class="collection-toolbar collection-toolbar-compact">
                <div class="list-filter-box">
                  <svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><circle cx="11" cy="11" r="8"/><line x1="21" y1="21" x2="16.65" y2="16.65"/></svg>
                  <input id="filterPlaylistInput" class="list-filter-input" type="search" autocomplete="off" spellcheck="false" value="${escapeHtml(state.filters.playlist || "")}" placeholder="${escapeHtml(t("filterPlaceholder"))}" />
                </div>
              </div>
            `;
          }
          html += `<div id="playlistTrackListWrap">${visiblePl.length ? renderTrackList(visiblePl, "playlistTrackList", false, { removablePlaylistId: isOwnedPl ? pl.id : 0 }) : `<p class="panel-empty-hint">${escapeHtml(t("noFilteredTracks"))}</p>`}</div>`;
        }
      }
      html += "</div>";
      root.innerHTML = html;
      const tracks = (pl && pl.tracks) || [];
      const plContext = buildPlaylistContextPayload(pl);
      const plOpts = isOwnedPl ? { removablePlaylistId: pl.id, ownPlaylistId: pl.id } : {};
      const playAll = document.getElementById("btnPlayPlAll");
      if (playAll) playAll.addEventListener("click", () => {
        if (isActivePlaylistContext(pl)) send("togglePlayPause");
        else playTracks(tracks, 0, plContext);
      });
      const shuf = document.getElementById("btnShufflePl");
      if (shuf) shuf.addEventListener("click", () => {
        if (!state.queue.shuffle) send("toggleShuffle");
        playTracks(tracks, Math.floor(Math.random() * Math.max(1, tracks.length)), plContext);
      });
      const delPl = document.getElementById("btnDeletePlaylist");
      if (delPl && pl) {
        let armed = false;
        let armTimer = 0;
        delPl.addEventListener("click", () => {
          if (!armed) {
            armed = true;
            delPl.textContent = t("confirmDeletePlaylist");
            armTimer = setTimeout(() => {
              armed = false;
              delPl.textContent = t("deletePlaylist");
            }, 4000);
          } else {
            clearTimeout(armTimer);
            delPl.disabled = true;
            send("deletePlaylist", { playlistId: pl.id });
          }
        });
      }
      const ext = document.getElementById("btnOpenPlExt");
      if (ext) ext.addEventListener("click", () => send("openExternal", { url: pl.permalinkUrl }));
      mountCollectionControls({
        filterKey: "playlist",
        inputId: "filterPlaylistInput",
        wrapId: "playlistTrackListWrap",
        listId: "playlistTrackList",
        playAllId: "__none",
        shuffleId: "__none",
        tracks,
        ctx: plContext,
        opts: plOpts,
      });
      return;
    }

    if (state.view === "artist") {
      const u = state.artistDetail.user;
      if (state.artistDetail.loading || !u) {
        html += `<div class="skeleton-grid">${"<div class='skeleton-card'></div>".repeat(4)}</div>`;
      } else {
        const showFollow = Boolean(!state.user || state.user.id !== u.id);
        html += `
          <div class="detail-hero">
            <div class="detail-cover-wrap round">
              ${PLACEHOLDER_DISC}
              ${imgTag(u.avatarUrl, "detail-cover")}
            </div>
            <div class="detail-body">
              <div class="detail-kind">${escapeHtml(t("artistLabel"))}</div>
              <h1 class="detail-title">${escapeHtml(u.username)}</h1>
              <div class="detail-meta">${formatNumber(u.followersCount)} · ${escapeHtml(formatTrackCount(u.trackCount))}</div>
              <div class="detail-actions">
                <button class="btn-accent" id="btnPlayArtistAll" type="button" ${state.artistDetail.tracks.length ? "" : "disabled"}>${escapeHtml(t("playAll"))}</button>
                ${showFollow ? `<button class="btn-secondary ${(isArtistFollowed(u.id) || u.followed) ? "active" : ""}" id="btnArtistFollow" data-follow-artist="${u.id}" type="button">${escapeHtml((isArtistFollowed(u.id) || u.followed) ? t("followingBtn") : t("followBtn"))}</button>` : ""}
                ${u.permalinkUrl ? `<button class="btn-ghost" id="btnOpenArtistExt" type="button">${escapeHtml(t("openInBrowser"))}</button>` : ""}
              </div>
            </div>
          </div>
          ${state.artistDetail.tracks.length ? `<section class="section"><div class="section-head"><h2 class="section-title">${escapeHtml(t("tracks"))}</h2></div>${renderTrackList(state.artistDetail.tracks, "artistTrackList")}</section>` : ""}
          ${state.artistDetail.playlists.length ? `<section class="section"><div class="section-head"><h2 class="section-title">${escapeHtml(t("playlists"))}</h2></div>${renderPlaylistCardsMarkup(state.artistDetail.playlists, "card-grid")}</section>` : ""}
        `;
      }
      html += "</div>";
      root.innerHTML = html;
      const artistCtx = u ? { kind: "artist", id: u.id, urn: "", title: u.username, permalinkUrl: u.permalinkUrl || "" } : null;
      const playAll = document.getElementById("btnPlayArtistAll");
      if (playAll) playAll.addEventListener("click", () => playTracks(state.artistDetail.tracks, 0, artistCtx));
      const followBtn = document.getElementById("btnArtistFollow");
      if (followBtn && u) {
        followBtn.addEventListener("click", () => {
          const curFollowed = isArtistFollowed(u.id) || Boolean(u.followed);
          send("toggleFollow", { artistId: u.id, follow: !curFollowed });
        });
      }
      const ext = document.getElementById("btnOpenArtistExt");
      if (ext && u) ext.addEventListener("click", () => send("openExternal", { url: u.permalinkUrl }));
      bindTrackListEvents(document.getElementById("artistTrackList"), state.artistDetail.tracks, artistCtx);
      bindPlaylistGridEvents(root, state.artistDetail.playlists);
      return;
    }

    if (state.view === "settings") {
      const s = state.settings;
      const net = state.network || {};
      const cacheMb = (state.cacheBytes / (1024 * 1024)).toFixed(1);
      const hkDefs = [
        { key: "hkPlayPause", label: t("hkPlayPauseLabel") },
        { key: "hkNext", label: t("hkNextLabel") },
        { key: "hkPrev", label: t("hkPrevLabel") },
        { key: "hkLike", label: t("hkLikeLabel") },
        { key: "hkMiniMode", label: t("hkMiniModeLabel") },
      ];
      const themeDefs = [
        { id: "espresso", label: t("surfaceEspresso"), accent: "#ff5500", dot: "#050608" },
        { id: "graphite", label: t("surfaceGraphite"), accent: "#c88e9b", dot: "#292929" },
        { id: "rose", label: t("surfaceRose"), accent: "#c88e9b", dot: "#c88e9b" },
        { id: "oled", label: t("surfaceOled"), accent: "#c88e9b", dot: "#000000" },
      ];
      const accentSwatches = ["#c88e9b", "#ff5500", "#8fa8c8", "#b7a6e0", "#8fbfae", "#e3b87a"];
      const curSurface = themeDefs.some((d) => d.id === s.themeSurface) ? s.themeSurface : "espresso";
      const curAccent = /^#[0-9a-f]{6}$/i.test(String(s.accentColor || "")) ? String(s.accentColor).toLowerCase() : "#ff5500";
      html += `
        <div class="page-header"><h1 class="page-title">${escapeHtml(t("settings"))}</h1></div>
        <div class="settings-stack">
          <section class="settings-section">
            <h2 class="settings-section-title">${escapeHtml(t("settingsAppearance"))}</h2>
            <div class="field-row">
              <div class="field-copy">
                <div class="field-label">${escapeHtml(t("themeSurfaceLabel"))}</div>
                <div class="field-hint">${escapeHtml(t("settingsAppearanceHint"))}</div>
              </div>
              <div class="field-control">
                <div class="theme-surface-group" role="group" aria-label="${escapeHtml(t("themeSurfaceLabel"))}">
                  ${themeDefs.map((d) => `
                    <button class="theme-pill ${d.id === curSurface ? "active" : ""}" data-surface="${d.id}" type="button" aria-pressed="${d.id === curSurface ? "true" : "false"}" title="${escapeHtml(d.label)}">
                      <span class="theme-pill-dot" style="background:${d.dot}"></span>${escapeHtml(d.label)}
                    </button>`).join("")}
                </div>
              </div>
            </div>
            <div class="field-row">
              <div class="field-copy">
                <div class="field-label">${escapeHtml(t("accentColorLabel"))}</div>
                <div class="field-hint">${escapeHtml(t("accentColorHint"))}</div>
              </div>
              <div class="field-control">
                <div class="accent-swatches">
                  ${accentSwatches.map((hex) => `
                    <button class="accent-swatch ${hex === curAccent ? "active" : ""}" data-accent="${hex}" type="button" aria-label="${hex}" title="${hex}" style="background:${hex}"></button>`).join("")}
                  <label class="accent-custom-wrap" title="${escapeHtml(t("customColorLabel"))}">
                    <input class="accent-color-native" id="accentColorNative" type="color" value="${curAccent}" aria-label="${escapeHtml(t("customColorLabel"))}" />
                    <span>${escapeHtml(t("customColorLabel"))}</span>
                  </label>
                  <button class="btn-ghost btn-compact accent-reset-btn" id="btnResetAccent" type="button">${escapeHtml(t("resetColorBtn"))}</button>
                </div>
              </div>
            </div>
          </section>

          <section class="settings-section">
            <h2 class="settings-section-title">${escapeHtml(t("settingsPlayback"))}</h2>
            <div class="field-row">
              <div class="field-copy"><div class="field-label">${escapeHtml(t("audioDevice"))}</div></div>
              <div class="field-control">
                <select id="selAudioDevice" class="select-input">
                  ${state.audioDevices
                    .map((d) => `<option value="${escapeHtml(d.id)}" ${d.id === s.audioDeviceId ? "selected" : ""}>${escapeHtml(d.name)}</option>`)
                    .join("")}
                </select>
              </div>
            </div>
            <div class="field-row">
              <div class="field-copy"><div class="field-label">${escapeHtml(t("globalHotkeys"))}</div></div>
              <label class="switch">
                <input id="chkMediaKeys" type="checkbox" ${s.globalMediaKeys ? "checked" : ""} />
                <span class="switch-track"></span>
              </label>
            </div>
            <div class="field-row">
              <div class="field-copy">
                <div class="field-label">${escapeHtml(t("normalizeSetting"))}</div>
                <div class="field-hint">${escapeHtml(t("normalizeHint"))}</div>
              </div>
              <label class="switch">
                <input id="chkNormalizeVolume" type="checkbox" ${s.normalizeVolume ? "checked" : ""} />
                <span class="switch-track"></span>
              </label>
            </div>
            <div class="field-row">
              <div class="field-copy"><div class="field-label">${escapeHtml(t("crossfadeSetting"))}</div></div>
              <div class="field-control">
                <select id="selCrossfade" class="select-input">
                  ${[0, 2, 4, 6, 8]
                    .map((sec) => `<option value="${sec}" ${(s.crossfadeSeconds || 0) === sec ? "selected" : ""}>${sec === 0 ? escapeHtml(t("crossfadeOff")) : `${sec} ${escapeHtml(t("crossfadeSec"))}`}</option>`)
                    .join("")}
                </select>
              </div>
            </div>
            <div class="field-row">
              <div class="field-copy"><div class="field-label">${escapeHtml(t("dspTitle"))}</div></div>
              <div class="field-control">
                <button class="btn-secondary btn-compact" id="btnOpenDspFromSettings" type="button">${escapeHtml(getDspChainSummary())}</button>
              </div>
            </div>
          </section>

          <section class="settings-section">
            <h2 class="settings-section-title">${escapeHtml(t("settingsApp"))}</h2>
            <div class="field-row">
              <div class="field-copy"><div class="field-label">${escapeHtml(t("language"))}</div></div>
              <div class="field-control">
                <select id="selLang" class="select-input">
                  <option value="ru" ${s.language === "ru" ? "selected" : ""}>Русский</option>
                  <option value="en" ${s.language === "en" ? "selected" : ""}>English</option>
                </select>
              </div>
            </div>
            <div class="field-row">
              <div class="field-copy">
                <div class="field-label">${escapeHtml(t("minimizeToTraySetting"))}</div>
                <div class="field-hint">${escapeHtml(t("minimizeToTrayHint"))}</div>
              </div>
              <label class="switch">
                <input id="chkMinimizeToTray" type="checkbox" ${s.minimizeToTray !== false ? "checked" : ""} />
                <span class="switch-track"></span>
              </label>
            </div>
            <div class="field-row">
              <div class="field-copy">
                <div class="field-label">${escapeHtml(t("discordRpc"))}</div>
                <div class="field-hint">${escapeHtml(t("discordRpcHint"))}</div>
              </div>
              <label class="switch">
                <input id="chkDiscordRpc" type="checkbox" ${s.discordRpc ? "checked" : ""} />
                <span class="switch-track"></span>
              </label>
            </div>
            <div class="field-row">
              <div class="field-copy">
                <div class="field-label">${escapeHtml(t("clearCache"))}</div>
                <div class="field-hint">${cacheMb} MB / ${s.cacheMaxMb} MB</div>
              </div>
              <div class="field-control">
                <button class="btn-secondary btn-compact" id="btnClearCache" type="button">${escapeHtml(t("clearCache"))}</button>
              </div>
            </div>
            <div class="field-row">
              <div class="field-copy">
                <div class="field-label">${escapeHtml(t("updateTitle"))}</div>
                <div class="field-hint" id="updateStatusHint">${escapeHtml(updateStatusText())}</div>
              </div>
              <div class="field-control">
                <span id="updateActionSlot">${updateActionHtml()}</span>
                <button class="btn-secondary btn-compact" id="btnCheckUpdate" type="button" ${state.updateInfo.status === "checking" ? "disabled" : ""}>${escapeHtml(t("checkUpdatesBtn"))}</button>
              </div>
            </div>
            <div class="field-row">
              <div class="field-copy">
                <div class="field-label">${escapeHtml(t("dislikedSetting"))}</div>
                <div class="field-hint">${escapeHtml(t("dislikedCountHint"))} ${state.dislikedCount || 0}</div>
              </div>
              <div class="field-control">
                <button class="btn-secondary btn-compact" id="btnClearDisliked" type="button" ${state.dislikedCount ? "" : "disabled"}>${escapeHtml(t("resetDisliked"))}</button>
              </div>
            </div>
            <div class="field-row">
              <div class="field-copy">
                <div class="field-label">${escapeHtml(t("account"))}</div>
                <div class="field-hint">${escapeHtml(state.user ? state.user.username : t("guestLabel"))}</div>
              </div>
              <div class="field-control">
                <button class="btn-ghost btn-compact" id="btnBrowserCheck" type="button">${escapeHtml(t("browserCheckBtn"))}</button>
                ${state.user ? "" : `<button class="btn-ghost btn-compact" id="btnSettingsToken" type="button">${escapeHtml(t("signInToken"))}</button>`}
                <button class="btn-secondary btn-compact" id="btnSettingsAuth" type="button">${escapeHtml(state.user ? t("signOut") : t("signInFull"))}</button>
              </div>
            </div>
          </section>

          <section class="settings-section">
            <h2 class="settings-section-title">${escapeHtml(t("settingsNetwork"))}</h2>
            <div class="field-row">
              <div class="field-copy">
                <div class="field-label">${escapeHtml(t("networkModeLabel"))}</div>
                <div class="field-hint">${escapeHtml(t("networkModeHint"))}</div>
              </div>
              <div class="field-control">
                <select id="selNetworkMode" class="select-input">
                  <option value="auto" ${s.networkMode === "auto" ? "selected" : ""}>${escapeHtml(t("netAutoOpt"))}</option>
                  <option value="bypass" ${s.networkMode === "bypass" ? "selected" : ""}>${escapeHtml(t("netBypassOpt"))}</option>
                  <option value="direct" ${s.networkMode === "direct" ? "selected" : ""}>${escapeHtml(t("netDirectOpt"))}</option>
                  <option value="custom" ${s.networkMode === "custom" ? "selected" : ""}>${escapeHtml(t("netCustomOpt"))}</option>
                </select>
              </div>
            </div>
            ${s.networkMode === "custom" ? `
              <div class="field-row">
                <div class="field-copy">
                  <div class="field-label">${escapeHtml(t("customProxyLabel"))}</div>
                  <div class="field-hint">${escapeHtml(t("customProxyHint"))}</div>
                </div>
                <div class="field-control proxy-input-wrap">
                  <input id="inpCustomProxy" class="text-input" type="text" value="${escapeHtml(s.customProxy || "")}" placeholder="127.0.0.1:2080" />
                </div>
              </div>
            ` : ""}
            <div class="field-row">
              <div class="diag-pills">
                <span class="diag-item"><span class="diag-dot ${net.checked ? (net.soundcloudOk ? "ok" : "fail") : ""}"></span>soundcloud.com</span>
                <span class="diag-item"><span class="diag-dot ${net.checked ? (net.apiOk ? "ok" : "fail") : ""}"></span>api-v2</span>
                <span class="diag-item"><span class="diag-dot ${net.checked ? (net.cdnOk ? "ok" : "fail") : ""}"></span>CDN Audio</span>
                ${net.checked && net.latencyMs ? `<span class="diag-item diag-ms">${net.latencyMs} ms</span>` : ""}
              </div>
              <button class="btn-secondary btn-compact" id="btnCheckNetwork" type="button">${escapeHtml(t("checkNetworkBtn"))}</button>
            </div>
          </section>

          <section class="settings-section">
            <h2 class="settings-section-title">${escapeHtml(t("settingsShortcuts"))}</h2>
            <div class="field-row">
              <div class="field-copy">
                <div class="field-label">${escapeHtml(t("customHotkeysToggle"))}</div>
                <div class="field-hint">${escapeHtml(t("customHotkeysSection"))}</div>
              </div>
              <label class="switch">
                <input id="chkCustomHotkeys" type="checkbox" ${s.customHotkeysEnabled !== false ? "checked" : ""} />
                <span class="switch-track"></span>
              </label>
            </div>
            <div class="shortcut-grid">
              ${hkDefs.map((hk) => {
                const isRec = state.recordingHotkeyKey === hk.key;
                const val = isRec ? t("hkRecordPrompt") : (s[hk.key] || "—");
                return `
                  <div class="shortcut-row">
                    <span>${escapeHtml(hk.label)}</span>
                    <button class="hotkey-capture-btn ${isRec ? "is-recording" : ""}" data-hk-key="${hk.key}" type="button" ${s.customHotkeysEnabled === false ? "disabled" : ""}>${escapeHtml(val)}</button>
                  </div>
                `;
              }).join("")}
            </div>
            <div class="shortcut-grid shortcut-grid-static">
              <div class="shortcut-row"><span>${escapeHtml(t("scMouseNav"))}</span><kbd class="keycap">Mouse 4 / 5</kbd></div>
              <div class="shortcut-row"><span>${escapeHtml(t("scPlayPause"))}</span><kbd class="keycap">Space</kbd></div>
              <div class="shortcut-row"><span>${escapeHtml(t("scSeek"))}</span><kbd class="keycap">J / K</kbd></div>
              <div class="shortcut-row"><span>${escapeHtml(t("scMute"))}</span><kbd class="keycap">M</kbd></div>
              <div class="shortcut-row"><span>${escapeHtml(t("scLike"))}</span><kbd class="keycap">Ctrl+L</kbd></div>
              <div class="shortcut-row"><span>${escapeHtml(t("scSearch"))}</span><kbd class="keycap">Ctrl+F</kbd></div>
            </div>
          </section>
        </div>
      `;
      html += "</div>";
      root.innerHTML = html;

      const syncAppearanceUi = () => {
        const surf = state.settings.themeSurface || "espresso";
        const accent = String(state.settings.accentColor || "#ff5500").toLowerCase();
        root.querySelectorAll(".theme-pill").forEach((btn) => {
          const on = btn.dataset.surface === surf;
          btn.classList.toggle("active", on);
          btn.setAttribute("aria-pressed", on ? "true" : "false");
        });
        root.querySelectorAll(".accent-swatch").forEach((btn) => {
          btn.classList.toggle("active", btn.dataset.accent === accent);
        });
        const native = document.getElementById("accentColorNative");
        if (native) native.value = /^#[0-9a-f]{6}$/i.test(accent) ? accent : "#ff5500";
      };
      root.querySelectorAll(".theme-pill").forEach((btn) => {
        btn.addEventListener("click", () => {
          const def = themeDefs.find((d) => d.id === btn.dataset.surface);
          if (!def) return;
          state.settings.themeSurface = def.id;
          state.settings.accentColor = def.accent;
          applyTheme(def.accent, def.id);
          syncAppearanceUi();
          send("updateSettings", { accentColor: def.accent, themeSurface: def.id });
        });
      });
      root.querySelectorAll(".accent-swatch").forEach((btn) => {
        btn.addEventListener("click", () => {
          const hex = btn.dataset.accent;
          state.settings.accentColor = hex;
          applyTheme(hex, state.settings.themeSurface);
          syncAppearanceUi();
          send("updateSettings", { accentColor: hex });
        });
      });
      const accentNative = document.getElementById("accentColorNative");
      if (accentNative) {
        accentNative.addEventListener("input", (e) => {
          const hex = String(e.target.value || "").toLowerCase();
          state.settings.accentColor = hex;
          applyTheme(hex, state.settings.themeSurface);
          syncAppearanceUi();
        });
        accentNative.addEventListener("change", (e) => {
          const hex = String(e.target.value || "").toLowerCase();
          state.settings.accentColor = hex;
          applyTheme(hex, state.settings.themeSurface);
          syncAppearanceUi();
          send("updateSettings", { accentColor: hex });
        });
      }
      const resetAccentBtn = document.getElementById("btnResetAccent");
      if (resetAccentBtn) {
        resetAccentBtn.addEventListener("click", () => {
          state.settings.accentColor = "#ff5500";
          applyTheme("#ff5500", state.settings.themeSurface);
          syncAppearanceUi();
          send("updateSettings", { accentColor: "#ff5500" });
        });
      }
      document.getElementById("selAudioDevice").addEventListener("change", (e) => send("updateSettings", { audioDeviceId: e.target.value }));
      document.getElementById("chkMediaKeys").addEventListener("change", (e) => send("updateSettings", { globalMediaKeys: e.target.checked }));
      document.getElementById("chkMinimizeToTray").addEventListener("change", (e) => send("updateSettings", { minimizeToTray: e.target.checked }));
      document.getElementById("chkCustomHotkeys").addEventListener("change", (e) => send("updateSettings", { customHotkeysEnabled: e.target.checked }));
      document.getElementById("chkDiscordRpc").addEventListener("change", (e) => send("updateSettings", { discordRpc: e.target.checked }));
      document.getElementById("selLang").addEventListener("change", (e) => send("updateSettings", { language: e.target.value }));
      document.getElementById("selNetworkMode").addEventListener("change", (e) => send("updateSettings", { networkMode: e.target.value }));
      const cpInp = document.getElementById("inpCustomProxy");
      if (cpInp) cpInp.addEventListener("change", (e) => send("updateSettings", { customProxy: e.target.value.trim() }));
      document.getElementById("btnCheckNetwork").addEventListener("click", () => send("checkNetwork"));
      const btnCheckUpdate = document.getElementById("btnCheckUpdate");
      if (btnCheckUpdate) {
        btnCheckUpdate.addEventListener("click", () => {
          state.updateInfo = { ...state.updateInfo, status: "checking" };
          btnCheckUpdate.disabled = true;
          refreshUpdateUi();
          send("checkUpdate");
        });
      }
      bindUpdateActionButtons();
      document.getElementById("btnBrowserCheck").addEventListener("click", () => send("openBrowserCheck", { url: "https://soundcloud.com/discover" }));
      document.getElementById("btnClearCache").addEventListener("click", () => send("clearCache"));
      const clrDisliked = document.getElementById("btnClearDisliked");
      if (clrDisliked) clrDisliked.addEventListener("click", () => send("clearDisliked"));
      document.getElementById("btnSettingsAuth").addEventListener("click", () => send(state.user ? "signOut" : "signIn"));
      document.getElementById("chkNormalizeVolume").addEventListener("change", (e) => {
        state.settings.normalizeVolume = e.target.checked;
        updateDspUi();
        send("setAudioDsp", { normalizeVolume: e.target.checked });
      });
      document.getElementById("selCrossfade").addEventListener("change", (e) => {
        const cf = Number(e.target.value);
        state.settings.crossfadeSeconds = cf;
        updateDspUi();
        send("setAudioDsp", { crossfadeSeconds: cf });
      });
      document.getElementById("btnOpenDspFromSettings").addEventListener("click", (e) => {
        e.stopPropagation();
        document.getElementById("dspPopover").classList.toggle("hidden");
      });
      root.querySelectorAll(".hotkey-capture-btn").forEach((btn) => {
        btn.addEventListener("click", () => {
          state.recordingHotkeyKey = btn.dataset.hkKey || "";
          renderMain();
        });
      });
      const tBtn = document.getElementById("btnSettingsToken");
      if (tBtn) tBtn.addEventListener("click", openTokenModal);
      return;
    }
  }

  function renderQueue() {
    const list = document.getElementById("queueList");
    const badge = document.getElementById("queueCountBadge");
    const sub = document.getElementById("queueSubtitle");
    const ctxBtn = document.getElementById("queueContextBtn");
    const tracks = state.queue.tracks || [];
    const totalSec = tracks.reduce((acc, tr) => acc + ((tr.durationMs || 0) / 1000), 0);
    badge.textContent = String(tracks.length);
    sub.textContent = tracks.length > 0 ? `${formatTrackCount(tracks.length)} · ${formatTime(totalSec)}` : formatTrackCount(0);

    if (state.playbackContext && state.playbackContext.title) {
      ctxBtn.textContent = `${t("fromContextPrefix")} ${state.playbackContext.title}`;
      ctxBtn.classList.remove("hidden");
    } else {
      ctxBtn.classList.add("hidden");
    }

    list.innerHTML = tracks
      .map(
        (tr, i) => `
          <div class="queue-item ${i === state.queue.currentIndex ? "active" : ""}" data-q-idx="${i}" draggable="true">
            <span class="queue-drag-grip" aria-hidden="true">
              <svg width="10" height="14" viewBox="0 0 10 14" fill="currentColor"><circle cx="2.5" cy="3" r="1.1"/><circle cx="7.5" cy="3" r="1.1"/><circle cx="2.5" cy="7" r="1.1"/><circle cx="7.5" cy="7" r="1.1"/><circle cx="2.5" cy="11" r="1.1"/><circle cx="7.5" cy="11" r="1.1"/></svg>
            </span>
            <div class="queue-item-art-wrap">
              ${PLACEHOLDER_DISC}
              ${imgTag(tr.artworkUrl, "queue-item-art")}
            </div>
            <div class="queue-item-info">
              <div class="queue-item-title">${escapeHtml(tr.title)}</div>
              <div class="queue-item-artist">${escapeHtml(tr.artistName)}</div>
            </div>
            <button class="icon-btn" data-q-del="${i}" type="button" title="Remove">
              <svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.5"><line x1="18" y1="6" x2="6" y2="18"/><line x1="6" y1="6" x2="18" y2="18"/></svg>
            </button>
          </div>
        `
      )
      .join("");

    let dragFromIdx = -1;
    list.querySelectorAll(".queue-item").forEach((el) => {
      const idx = Number(el.dataset.qIdx);
      el.addEventListener("click", (e) => {
        if (e.target.closest("[data-q-del]")) return;
        send("jumpQueue", { index: idx });
      });
      el.addEventListener("dragstart", (e) => {
        dragFromIdx = idx;
        el.classList.add("is-dragging");
        if (e.dataTransfer) {
          e.dataTransfer.effectAllowed = "move";
          e.dataTransfer.setData("text/plain", String(idx));
        }
      });
      el.addEventListener("dragover", (e) => {
        if (dragFromIdx < 0 || dragFromIdx === idx) return;
        e.preventDefault();
        if (e.dataTransfer) e.dataTransfer.dropEffect = "move";
        const rect = el.getBoundingClientRect();
        const isTop = e.clientY < rect.top + rect.height / 2;
        el.classList.toggle("drag-over-top", isTop);
        el.classList.toggle("drag-over-bottom", !isTop);
      });
      el.addEventListener("dragleave", () => {
        el.classList.remove("drag-over-top", "drag-over-bottom");
      });
      el.addEventListener("drop", (e) => {
        e.preventDefault();
        el.classList.remove("drag-over-top", "drag-over-bottom");
        if (dragFromIdx < 0 || dragFromIdx === idx) return;
        const from = dragFromIdx;
        dragFromIdx = -1;
        send("reorderQueue", { fromIndex: from, toIndex: idx });
      });
      el.addEventListener("dragend", () => {
        dragFromIdx = -1;
        list.querySelectorAll(".queue-item").forEach((item) => {
          item.classList.remove("is-dragging", "drag-over-top", "drag-over-bottom");
        });
      });
    });
    list.querySelectorAll("[data-q-del]").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        send("removeQueue", { index: Number(btn.dataset.qDel) });
      });
    });

    document.getElementById("btnShuffle").classList.toggle("active", Boolean(state.queue.shuffle));
    const repBtn = document.getElementById("btnRepeat");
    repBtn.classList.toggle("active", state.queue.repeat !== "off");
    document.getElementById("repeatOneDot").classList.toggle("hidden", state.queue.repeat !== "one");
  }

  function syncCoverImg(imgEl, url) {
    if (!imgEl) return;
    if (url) {
      const small = imgEl.id === "playerCover" || imgEl.id === "miniCover" || imgEl.id === "miniBackdropImg";
      const src = mobileArtUrl(url, small);
      if (imgEl.getAttribute("src") !== src) {
        imgEl.classList.remove("is-empty");
        imgEl.decoding = "async";
        imgEl.src = src;
      }
    } else {
      imgEl.classList.add("is-empty");
      imgEl.removeAttribute("src");
    }
  }

  // Mobile full-screen Now Playing sheet (Spotify-like)
  function paintMobileNowSeek(ratio) {
    const seek = document.getElementById("mnpSeek");
    if (!seek) return;
    const r = Math.max(0, Math.min(1, Number(ratio) || 0));
    seek.style.setProperty("--mnp-seek", `${(r * 100).toFixed(1)}%`);
  }

  function updateMobileNowSheet() {
    if (!MOBILE_OPT) return;
    const sheet = document.getElementById("mobileNowSheet");
    if (!sheet) return;
    const tr = state.nowPlaying;
    if (!tr) {
      closeMobileNowSheet();
      return;
    }
    if (sheet.getAttribute("aria-hidden") !== "false") return;

    syncCoverImg(document.getElementById("mnpCover"), tr.artworkUrl || "");

    const titleEl = document.getElementById("mnpTitle");
    if (titleEl && titleEl.textContent !== (tr.title || "")) titleEl.textContent = tr.title || "";
    const artistEl = document.getElementById("mnpArtist");
    if (artistEl) {
      if (artistEl.textContent !== (tr.artistName || "")) artistEl.textContent = tr.artistName || "";
      const canOpenArtist = Number(tr.artistId || 0) > 0;
      artistEl.disabled = !canOpenArtist;
      artistEl.classList.toggle("is-static", !canOpenArtist);
    }
    const ctxEl = document.getElementById("mnpContext");
    if (ctxEl) {
      const ctxTitle = state.playbackContext && state.playbackContext.title ? state.playbackContext.title : "";
      const label = ctxTitle || t("nowPlayingNav");
      if (ctxEl.textContent !== label) ctxEl.textContent = label;
    }

    const st = state.progress.state;
    const isPlaying = st === "playing" || st === "buffering";
    const ip = document.getElementById("mnpIconPlay");
    const ipau = document.getElementById("mnpIconPause");
    if (ip && ipau) {
      ip.classList.toggle("hidden", isPlaying);
      ipau.classList.toggle("hidden", !isPlaying);
    }
    const shuffleBtn = document.getElementById("mnpShuffle");
    if (shuffleBtn) shuffleBtn.classList.toggle("active", Boolean(state.queue.shuffle));
    const shuffleDot = document.getElementById("mnpShuffleDot");
    if (shuffleDot) shuffleDot.classList.toggle("hidden", !state.queue.shuffle);
    const repeatBtn = document.getElementById("mnpRepeat");
    if (repeatBtn) repeatBtn.classList.toggle("active", state.queue.repeat !== "off");
    const repeatOne = document.getElementById("mnpRepeatOne");
    if (repeatOne) repeatOne.classList.toggle("hidden", state.queue.repeat !== "one");

    const likeBtn = document.getElementById("mnpLike");
    if (likeBtn) {
      const liked = Boolean(tr.liked);
      likeBtn.classList.toggle("active", liked);
      likeBtn.classList.toggle("is-pending", state.pendingLikes.has(tr.id));
      likeBtn.setAttribute("aria-pressed", liked ? "true" : "false");
      const svg = likeBtn.querySelector("svg");
      if (svg) svg.setAttribute("fill", liked ? "currentColor" : "none");
    }
    const dspLabel = document.getElementById("mnpDspLabel");
    if (dspLabel) {
      const badge = document.getElementById("dspBadgeText");
      dspLabel.textContent = `DSP ${(badge && badge.textContent) || "100%"}`;
    }

    const dur = state.progress.durationSec || ((tr.durationMs || 0) / 1000);
    const pos = state.progress.positionSec || 0;
    const elapsedEl = document.getElementById("mnpElapsed");
    const durEl = document.getElementById("mnpDuration");
    if (durEl) durEl.textContent = formatTime(dur);
    if (!state.mnpSeeking) {
      const ratio = dur > 0 ? Math.max(0, Math.min(1, pos / dur)) : 0;
      const seek = document.getElementById("mnpSeek");
      if (seek) seek.value = String(Math.round(ratio * 1000));
      paintMobileNowSeek(ratio);
      if (elapsedEl) elapsedEl.textContent = formatTime(pos);
    }
  }

  function openMobileNowSheet() {
    if (!MOBILE_OPT || !state.nowPlaying) return;
    const sheet = document.getElementById("mobileNowSheet");
    if (!sheet) return;
    const qd = document.getElementById("queueDrawer");
    if (qd && !qd.classList.contains("collapsed")) {
      const closeQ = document.getElementById("btnCloseQueue");
      if (closeQ) closeQ.click();
    }
    const dsp = document.getElementById("dspPopover");
    if (dsp && !dsp.classList.contains("hidden")) dsp.classList.add("hidden");
    state.mnpSeeking = false;
    sheet.hidden = false;
    sheet.setAttribute("aria-hidden", "false");
    document.body.classList.add("aswain-mnp-open");
    updateMobileNowSheet();
    void sheet.offsetWidth;
    sheet.classList.add("is-open");
  }

  function closeMobileNowSheet() {
    const sheet = document.getElementById("mobileNowSheet");
    if (!sheet) return;
    state.mnpSeeking = false;
    sheet.classList.remove("is-open");
    sheet.setAttribute("aria-hidden", "true");
    document.body.classList.remove("aswain-mnp-open");
  }

  function updateMiniDeck() {
    // Desktop-only mini player is hidden on Android; skip its DOM/image work every tick.
    if (MOBILE_OPT) return;
    const tr = state.nowPlaying;
    const artUrl = tr && tr.artworkUrl ? tr.artworkUrl : "";
    if (!MOBILE_OPT) {
      syncCoverImg(document.getElementById("miniCover"), artUrl);
      syncCoverImg(document.getElementById("miniBackdropImg"), artUrl);
    }

    const titleEl = document.getElementById("miniTitle");
    const artistEl = document.getElementById("miniArtist");
    if (titleEl) titleEl.textContent = tr ? tr.title : t("nothingPlaying");
    if (artistEl) artistEl.textContent = tr ? tr.artistName : "aswain";

    const st = state.progress.state;
    const isPlaying = st === "playing" || st === "buffering";
    const ip = document.getElementById("miniIconPlay");
    const ipau = document.getElementById("miniIconPause");
    if (ip && ipau) {
      ip.classList.toggle("hidden", isPlaying);
      ipau.classList.toggle("hidden", !isPlaying);
    }

    const likeBtn = document.getElementById("btnMiniLike");
    if (likeBtn) {
      const liked = Boolean(tr && tr.liked);
      likeBtn.classList.toggle("active", liked);
      const svg = likeBtn.querySelector("svg");
      if (svg) svg.setAttribute("fill", liked ? "currentColor" : "none");
    }
    const dislikeBtn = document.getElementById("btnMiniDislike");
    if (dislikeBtn) {
      dislikeBtn.classList.toggle("active", Boolean(tr && state.dislikedTracks.has(tr.id)));
    }

    const dur = tr ? (state.progress.durationSec || ((tr.durationMs || 0) / 1000)) : 0;
    const pos = tr ? (state.progress.positionSec || 0) : 0;
    const te = document.getElementById("miniTimeElapsed");
    const td = document.getElementById("miniTimeDuration");
    if (te) te.textContent = tr ? formatTime(pos) : "0:00";
    if (td) td.textContent = tr ? formatTime(dur) : "0:00";
    if (state.miniMode) {
      drawMiniWaveform();
    }
  }

  function renderPlayerBar() {
    const tr = state.nowPlaying;
    const bar = document.getElementById("playerBar");
    const idleSlot = document.getElementById("playerIdleSlot");
    const coverBtn = document.getElementById("btnOpenNowPlaying");
    const coverEl = document.getElementById("playerCover");
    const metaBlock = document.getElementById("playerMetaBlock");
    const trackActions = document.getElementById("playerTrackActions");

    bar.classList.toggle("is-idle", !tr);
    idleSlot.classList.toggle("hidden", Boolean(tr));
    coverBtn.classList.toggle("hidden", !tr);
    metaBlock.classList.toggle("hidden", !tr);
    trackActions.classList.toggle("hidden", !tr);

    const artUrl = tr && tr.artworkUrl ? tr.artworkUrl : "";
    syncCoverImg(coverEl, artUrl);
    const firstHeroArt = (
      state.discover
      && Array.isArray(state.discover.sections)
      && state.discover.sections[0]
      && Array.isArray(state.discover.sections[0].items)
      && state.discover.sections[0].items[0]
      && state.discover.sections[0].items[0].artworkUrl
    ) || "";
    if (!MOBILE_OPT) {
      syncCoverImg(document.getElementById("workspaceAmbientImg"), artUrl || firstHeroArt);
    }

    const navNowChip = document.getElementById("navNowChip");
    if (navNowChip) {
      const playingNow = state.progress.state === "playing" || state.progress.state === "buffering";
      navNowChip.classList.toggle("has-track", Boolean(tr));
      navNowChip.classList.toggle("is-live", Boolean(tr && playingNow));
    }

    document.getElementById("playerTitle").textContent = tr ? tr.title : "";
    document.getElementById("playerArtist").textContent = tr ? tr.artistName : "";
    const pCtxBtn = document.getElementById("playerContextBtn");
    if (tr && state.playbackContext && state.playbackContext.title) {
      pCtxBtn.textContent = `· ${state.playbackContext.title}`;
      pCtxBtn.classList.remove("hidden");
    } else {
      pCtxBtn.classList.add("hidden");
    }

    document.getElementById("playerSnipTag").classList.toggle("hidden", !(tr && (state.isSnipped || tr.isSnipped)));
    document.getElementById("codecLabel").textContent = tr ? state.codecLabel : "";

    const likeBtn = document.getElementById("btnPlayerLike");
    const dislikeBtn = document.getElementById("btnPlayerDislike");
    const copyLinkBtn = document.getElementById("btnPlayerCopyLink");
    if (tr) {
      likeBtn.classList.toggle("active", Boolean(tr.liked));
      likeBtn.classList.toggle("is-pending", state.pendingLikes.has(tr.id));
      likeBtn.querySelector("svg").setAttribute("fill", tr.liked ? "currentColor" : "none");
      if (dislikeBtn) dislikeBtn.classList.toggle("active", state.dislikedTracks.has(tr.id));
      if (copyLinkBtn) copyLinkBtn.classList.toggle("hidden", !tr.permalinkUrl);
    } else {
      likeBtn.classList.remove("active", "is-pending");
      likeBtn.querySelector("svg").setAttribute("fill", "none");
      if (dislikeBtn) dislikeBtn.classList.remove("active");
      if (copyLinkBtn) copyLinkBtn.classList.add("hidden");
    }

    const st = state.progress.state;
    const isPlaying = st === "playing" || st === "buffering";
    const pDur = state.progress.durationSec || ((tr && tr.durationMs ? tr.durationMs : 0) / 1000);
    const pRatio = tr && pDur > 0 ? Math.min(1, Math.max(0, (state.progress.positionSec || 0) / pDur)) : 0;
    bar.classList.toggle("is-playing", Boolean(tr) && isPlaying);
    document.getElementById("iconPlay").classList.toggle("hidden", isPlaying);
    document.getElementById("iconPause").classList.toggle("hidden", !isPlaying);

    if (tr) {
      const dur = state.progress.durationSec || ((tr.durationMs || 0) / 1000);
      document.getElementById("timeElapsed").textContent = formatTime(state.progress.positionSec || 0);
      document.getElementById("timeDuration").textContent = formatTime(dur);
    } else {
      document.getElementById("timeElapsed").textContent = "";
      document.getElementById("timeDuration").textContent = "";
    }

    const liveTc = document.getElementById("commentLiveTimecode");
    if (liveTc && tr) {
      liveTc.textContent = formatTime(state.progress.positionSec || 0);
    }

    updateMiniDeck();
    updateMobileNowSheet();
    drawWaveform();
  }

  function drawWaveformBars(canvas, wrap, h, hoverRatio, targetBars = 0) {
    if (!canvas || !wrap) return;
    const dpr = MOBILE_OPT ? Math.min(1.5, window.devicePixelRatio || 1) : (window.devicePixelRatio || 1);
    const w = wrap.clientWidth;
    if (w <= 0) return;
    if (canvas.width !== Math.floor(w * dpr) || canvas.height !== Math.floor(h * dpr)) {
      canvas.width = Math.floor(w * dpr);
      canvas.height = Math.floor(h * dpr);
    }
    const ctx = canvas.getContext("2d");
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, w, h);

    if (!state.nowPlaying) {
      ctx.fillStyle = "rgba(244, 245, 247, 0.08)";
      ctx.fillRect(0, Math.floor(h * 0.5) - 1, w, 2);
      return;
    }

    const raw = state.waveform.length
      ? state.waveform
      : fallbackWaveform(state.nowPlaying.id);
    let bars = raw;
    if (targetBars > 0 && raw.length > targetBars) {
      bars = [];
      for (let i = 0; i < targetBars; i++) {
        bars.push(raw[Math.floor((i * raw.length) / targetBars)]);
      }
    }

    const trDur = state.progress.durationSec || ((state.nowPlaying.durationMs || 0) / 1000);
    const playRatio = trDur > 0 ? Math.min(1, Math.max(0, state.progress.positionSec / trDur)) : 0;
    const bufRatio = trDur > 0 ? Math.min(1, Math.max(playRatio, state.progress.bufferedSec / trDur)) : 0;

    const count = bars.length;
    const step = w / count;
    const barW = Math.max(1.5, step - 1.5);
    const midY = h * 0.68;
    const acc = getAccentRgb();
    const ink = parseCssColor(getComputedStyle(document.documentElement).getPropertyValue("--text-primary"), [244, 240, 232]);
    const accRgb = `${acc.r}, ${acc.g}, ${acc.b}`;
    const inkRgb = `${ink[0]}, ${ink[1]}, ${ink[2]}`;

    for (let i = 0; i < count; i++) {
      const ratio = i / count;
      const amp = bars[i];
      const topH = Math.max(2, amp * (h * 0.58));
      const botH = Math.max(1.5, amp * (h * 0.22));
      const x = i * step;

      if (ratio <= playRatio) {
        ctx.fillStyle = `rgb(${accRgb})`;
      } else if (hoverRatio !== null && ratio <= hoverRatio) {
        ctx.fillStyle = `rgba(${accRgb}, 0.52)`;
      } else if (ratio <= bufRatio) {
        ctx.fillStyle = `rgba(${inkRgb}, 0.34)`;
      } else {
        ctx.fillStyle = `rgba(${inkRgb}, 0.14)`;
      }

      const rBar = Math.min(2, barW / 2);
      ctx.beginPath();
      if (ctx.roundRect) {
        ctx.roundRect(x, midY - topH, barW, topH, [rBar, rBar, 0, 0]);
      } else {
        ctx.rect(x, midY - topH, barW, topH);
      }
      ctx.fill();
      ctx.fillStyle = ratio <= playRatio ? `rgba(${accRgb}, 0.36)` : `rgba(${inkRgb}, 0.08)`;
      ctx.beginPath();
      if (ctx.roundRect) {
        ctx.roundRect(x, midY + 1, barW, botH, [0, 0, rBar, rBar]);
      } else {
        ctx.rect(x, midY + 1, barW, botH);
      }
      ctx.fill();
    }
  }

  function drawWaveform() {
    drawWaveformBars(
      document.getElementById("waveformCanvas"),
      document.getElementById("waveformWrap"),
      28,
      state.hoverRatio
    );
  }

  function drawMiniWaveform() {
    drawWaveformBars(
      document.getElementById("miniWaveformCanvas"),
      document.getElementById("miniProgressWrap"),
      22,
      state.miniHoverRatio,
      54
    );
  }

  let lastSpectrumDrawTs = 0;
  let specSizeCache = { canvas: null, w: 0, h: 0, dirty: true };
  window.addEventListener("resize", () => { specSizeCache.dirty = true; });

  // "Star field" spectrum scene: a framed horizon ruled with ticks, thin stems rising from the
  // ground with four-ray stars on top. Everything is driven by the 64 log-spaced audio bands
  // and colored from the active theme CSS variables (accent + surface + text).
  function parseCssColor(value, fallback) {
    const raw = String(value || "").trim();
    if (!raw) return fallback;
    const hex = /^#([0-9a-f]{3}|[0-9a-f]{6})$/i.exec(raw);
    if (hex) {
      let h = hex[1];
      if (h.length === 3) h = h.split("").map((c) => c + c).join("");
      const n = parseInt(h, 16);
      return [(n >> 16) & 255, (n >> 8) & 255, n & 255];
    }
    const rgb = /^rgba?\(\s*([0-9.]+)[,\s]+([0-9.]+)[,\s]+([0-9.]+)/i.exec(raw);
    if (rgb) return [Math.round(Number(rgb[1])), Math.round(Number(rgb[2])), Math.round(Number(rgb[3]))];
    return fallback;
  }

  function readSpectrumPalette() {
    const cs = getComputedStyle(document.documentElement);
    const accent = getAccentRgb();
    const text = parseCssColor(cs.getPropertyValue("--text-primary"), [244, 240, 232]);
    const muted = parseCssColor(cs.getPropertyValue("--text-muted"), [121, 115, 105]);
    const bgPage = parseCssColor(cs.getPropertyValue("--bg-page"), [18, 17, 16]);
    const bgSurface = parseCssColor(cs.getPropertyValue("--bg-surface"), [27, 25, 23]);
    const accentRgb = [accent.r, accent.g, accent.b];
    return {
      accent: accentRgb,
      accentSoft: mixRgb(accent.r, accent.g, accent.b, text[0], text[1], text[2], 0.40),
      accentGlow: mixRgb(accent.r, accent.g, accent.b, text[0], text[1], text[2], 0.74),
      text,
      muted,
      bgPage,
      bgSurface,
      top: mixRgb(bgSurface[0], bgSurface[1], bgSurface[2], text[0], text[1], text[2], 0.055),
    };
  }

  const STAR_SPEC = {
    count: 0,
    lift: [],
    energy: [],
    twinkle: [],
    low: 0,
    peak: 0.3,
    dust: [],
    time: 0,
    lastNow: 0,
    palette: null,
    paletteKey: "",
  };

  function rgbaC(c, a) {
    return `rgba(${c[0]}, ${c[1]}, ${c[2]}, ${a})`;
  }

  function initStarDust() {
    if (STAR_SPEC.dust.length) return;
    let seed = 20261230;
    const rnd = () => {
      seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
      return seed / 4294967296;
    };
    const dustCount = MOBILE_OPT ? 10 : 24;
    for (let i = 0; i < dustCount; i++) {
      STAR_SPEC.dust.push({
        x: rnd(),
        y: 0.06 + rnd() * 0.62,
        r: 0.45 + rnd() * 1.05,
        a: 0.07 + rnd() * 0.2,
        ph: rnd() * Math.PI * 2,
        sp: 0.25 + rnd() * 0.6,
        tint: rnd(),
      });
    }
  }

  function drawFourRayStar(ctx, x, y, r, alpha, rot, coreCol, glowCol) {
    if (r <= 0.2 || alpha <= 0.01) return;
    ctx.save();
    ctx.translate(x, y);
    ctx.rotate(rot);
    if (MOBILE_OPT) {
      // Cheap halo for phones (no per-star radial gradient allocation)
      ctx.fillStyle = rgbaC(glowCol, 0.16 * alpha);
      ctx.beginPath();
      ctx.arc(0, 0, r * 2.1, 0, Math.PI * 2);
      ctx.fill();
    } else {
      const halo = ctx.createRadialGradient(0, 0, 0, 0, 0, r * 3.2);
      halo.addColorStop(0, rgbaC(glowCol, 0.30 * alpha));
      halo.addColorStop(0.45, rgbaC(glowCol, 0.10 * alpha));
      halo.addColorStop(1, rgbaC(glowCol, 0));
      ctx.fillStyle = halo;
      ctx.beginPath();
      ctx.arc(0, 0, r * 3.2, 0, Math.PI * 2);
      ctx.fill();
    }

    // 4-point sparkle body with concave sides
    const R = r * 1.9;
    const waist = r * 0.24;
    ctx.fillStyle = rgbaC(coreCol, Math.min(1, 0.6 + 0.4 * alpha));
    ctx.beginPath();
    ctx.moveTo(0, -R);
    ctx.quadraticCurveTo(waist, -waist, R, 0);
    ctx.quadraticCurveTo(waist, waist, 0, R);
    ctx.quadraticCurveTo(-waist, waist, -R, 0);
    ctx.quadraticCurveTo(-waist, -waist, 0, -R);
    ctx.closePath();
    ctx.fill();

    // short diagonal rays (asterisk feel, close to the hand-drawn reference)
    ctx.strokeStyle = rgbaC(coreCol, 0.7 * alpha);
    ctx.lineWidth = Math.max(0.9, r * 0.2);
    ctx.lineCap = "round";
    const d = r * 1.1;
    const inner = d * 0.18;
    const c45 = Math.SQRT1_2;
    ctx.beginPath();
    ctx.moveTo(c45 * inner, c45 * inner);
    ctx.lineTo(c45 * d, c45 * d);
    ctx.moveTo(-c45 * inner, c45 * inner);
    ctx.lineTo(-c45 * d, c45 * d);
    ctx.moveTo(c45 * inner, -c45 * inner);
    ctx.lineTo(c45 * d, -c45 * d);
    ctx.moveTo(-c45 * inner, -c45 * inner);
    ctx.lineTo(-c45 * d, -c45 * d);
    ctx.stroke();

    ctx.fillStyle = `rgba(255, 255, 255, ${Math.min(0.95, 0.4 + 0.55 * alpha)})`;
    ctx.beginPath();
    ctx.arc(0, 0, Math.max(0.8, r * 0.34), 0, Math.PI * 2);
    ctx.fill();
    ctx.restore();
  }

  function drawSpectrum() {
    if (MOBILE_OPT) return false;
    const canvas = document.getElementById("nowSpectrumCanvas");
    if (!canvas) return false;
    if (specSizeCache.canvas !== canvas || specSizeCache.dirty || !specSizeCache.w || !specSizeCache.h) {
      specSizeCache.canvas = canvas;
      specSizeCache.w = canvas.clientWidth || 0;
      specSizeCache.h = canvas.clientHeight || 0;
      specSizeCache.dirty = false;
    }
    const w = Math.floor(specSizeCache.w);
    const h = Math.floor(specSizeCache.h);
    if (!w || !h) return false;

    const dpr = MOBILE_OPT ? 1 : Math.min(2, window.devicePixelRatio || 1);
    if (canvas.width !== Math.round(w * dpr) || canvas.height !== Math.round(h * dpr)) {
      canvas.width = Math.round(w * dpr);
      canvas.height = Math.round(h * dpr);
    }
    const ctx = canvas.getContext("2d");
    if (!ctx) return false;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, w, h);

    const nowMs = performance.now();
    let dt = STAR_SPEC.lastNow ? (nowMs - STAR_SPEC.lastNow) / 1000 : 0.016;
    STAR_SPEC.lastNow = nowMs;
    if (!(dt > 0)) dt = 0.016;
    dt = Math.min(0.05, Math.max(0.004, dt));
    STAR_SPEC.time += dt;
    const time = STAR_SPEC.time;

    const surfaceKey = `${specThemeRev}|${document.documentElement.getAttribute("data-surface") || ""}|${getAccentRgb().hex}`;
    if (!STAR_SPEC.palette || STAR_SPEC.paletteKey !== surfaceKey) {
      STAR_SPEC.palette = readSpectrumPalette();
      STAR_SPEC.paletteKey = surfaceKey;
    }
    const pal = STAR_SPEC.palette;
    initStarDust();

    // ---- Scene geometry ----
    const pad = 2;
    const fw = w - pad * 2;
    const fh = h - pad * 2;
    const frameR = Math.min(18, Math.max(10, h * 0.09));
    const left = pad + 14;
    const right = w - pad - 14;
    const spanW = right - left;
    const topLimit = pad + 34; // keep the top-right clear for the DSP button
    const horizonY = Math.round(h * 0.79);
    const bottomPad = Math.round(h * 0.055);

    // ---- Framed scene with rounded corners ----
    const framePath = new Path2D();
    framePath.moveTo(pad + frameR, pad);
    framePath.lineTo(pad + fw - frameR, pad);
    framePath.quadraticCurveTo(pad + fw, pad, pad + fw, pad + frameR);
    framePath.lineTo(pad + fw, pad + fh - frameR);
    framePath.quadraticCurveTo(pad + fw, pad + fh, pad + fw - frameR, pad + fh);
    framePath.lineTo(pad + frameR, pad + fh);
    framePath.quadraticCurveTo(pad, pad + fh, pad, pad + fh - frameR);
    framePath.lineTo(pad, pad + frameR);
    framePath.quadraticCurveTo(pad, pad, pad + frameR, pad);
    framePath.closePath();

    ctx.save();
    ctx.clip(framePath);

    const bg = ctx.createLinearGradient(0, pad, 0, h - pad);
    bg.addColorStop(0, rgbaC(pal.top, 1));
    bg.addColorStop(0.6, rgbaC(pal.bgSurface, 1));
    bg.addColorStop(1, rgbaC(pal.bgPage, 1));
    ctx.fillStyle = bg;
    ctx.fillRect(0, 0, w, h);

    if (!MOBILE_OPT) {
      const wash = ctx.createRadialGradient(w * 0.5, horizonY + 10, 0, w * 0.5, horizonY + 10, Math.max(w * 0.6, h * 2.0));
      wash.addColorStop(0, rgbaC(pal.accent, 0.14));
      wash.addColorStop(0.42, rgbaC(pal.accent, 0.045));
      wash.addColorStop(1, rgbaC(pal.accent, 0));
      ctx.fillStyle = wash;
      ctx.fillRect(0, 0, w, h);

      const vig = ctx.createRadialGradient(w * 0.5, h * 0.5, Math.min(w, h) * 0.28, w * 0.5, h * 0.5, Math.max(w, h) * 0.8);
      vig.addColorStop(0, "rgba(0, 0, 0, 0)");
      vig.addColorStop(1, "rgba(0, 0, 0, 0.30)");
      ctx.fillStyle = vig;
      ctx.fillRect(0, 0, w, h);
    }

    // floating dust motes
    for (let i = 0; i < STAR_SPEC.dust.length; i++) {
      const d = STAR_SPEC.dust[i];
      const mx = ((d.x + time * 0.005 * d.sp) % 1) * w;
      const my = d.y * h + Math.sin(time * d.sp + d.ph) * 3.2;
      const tw = 0.5 + 0.5 * Math.sin(time * (0.5 + d.sp) + d.ph);
      ctx.fillStyle = rgbaC(d.tint > 0.72 ? pal.accent : pal.accentSoft, d.a * (0.35 + 0.65 * tw));
      ctx.beginPath();
      ctx.arc(mx, my, d.r, 0, Math.PI * 2);
      ctx.fill();
    }

    // ---- Spectrum data ----
    const srcBars = Array.isArray(state.spectrumTarget) ? state.spectrumTarget : [];
    const srcLen = srcBars.length || 64;
    const stemCount = Math.max(14, Math.min(38, Math.floor(spanW / 26)));
    if (STAR_SPEC.count !== stemCount) {
      STAR_SPEC.count = stemCount;
      STAR_SPEC.lift = new Array(stemCount).fill(0);
      STAR_SPEC.energy = new Array(stemCount).fill(0);
      STAR_SPEC.twinkle = [];
      for (let i = 0; i < stemCount; i++) STAR_SPEC.twinkle.push((i * 2.399) % (Math.PI * 2));
    }

    let lowSum = 0;
    let lowCnt = 0;
    for (let i = 0; i < Math.min(srcLen, 6); i++) {
      const v = Number(srcBars[i] || 0);
      if (Number.isFinite(v)) {
        lowSum += v;
        lowCnt++;
      }
    }
    const lowAvg = lowCnt ? Math.max(0, Math.min(1, lowSum / lowCnt)) : 0;
    STAR_SPEC.low += (lowAvg - STAR_SPEC.low) * (1 - Math.exp(-dt * 9));
    const lowLevel = STAR_SPEC.low;

    const maxH = Math.max(26, horizonY - topLimit);
    for (let i = 0; i < stemCount; i++) {
      const t = stemCount > 1 ? i / (stemCount - 1) : 0;
      const binF = Math.pow(t, 0.92) * (srcLen - 1);
      const b0 = Math.max(0, Math.min(srcLen - 1, Math.floor(binF)));
      const b1 = Math.min(srcLen - 1, b0 + 1);
      const mix = binF - b0;
      const v0 = Number(srcBars[b0] || 0);
      const v1 = Number(srcBars[b1] || 0);
      let target = (Number.isFinite(v0) ? v0 : 0) * (1 - mix) + (Number.isFinite(v1) ? v1 : 0) * mix;
      target = Math.max(0, Math.min(1, target));
      const prevLift = STAR_SPEC.lift[i];
      STAR_SPEC.lift[i] = prevLift + (target - prevLift) * (1 - Math.exp(-dt * (target > prevLift ? 13 : 4.2)));
      const prevE = STAR_SPEC.energy[i];
      STAR_SPEC.energy[i] = prevE + (target - prevE) * (1 - Math.exp(-dt * (target > prevE ? 16 : 5.5)));
    }
    // Auto gain: normalize to the loudest band so quiet mixes still draw tall spires.
    let frameMax = 0;
    for (let i = 0; i < stemCount; i++) frameMax = Math.max(frameMax, STAR_SPEC.lift[i] || 0);
    STAR_SPEC.peak = Math.max(0.22, STAR_SPEC.peak * Math.exp(-dt * 0.25), frameMax);

    // ---- Horizon line ----
    const hg = ctx.createLinearGradient(left, 0, right, 0);
    hg.addColorStop(0, rgbaC(pal.text, 0.05));
    hg.addColorStop(0.12, rgbaC(pal.text, 0.32));
    hg.addColorStop(0.5, rgbaC(pal.accentGlow, 0.66));
    hg.addColorStop(0.88, rgbaC(pal.text, 0.32));
    hg.addColorStop(1, rgbaC(pal.text, 0.05));
    ctx.strokeStyle = hg;
    ctx.lineWidth = 1.4;
    ctx.beginPath();
    ctx.moveTo(left - 6, horizonY);
    ctx.lineTo(right + 6, horizonY);
    ctx.stroke();

    const gr = ctx.createLinearGradient(0, horizonY - 18, 0, horizonY + 18);
    gr.addColorStop(0, rgbaC(pal.accent, 0));
    gr.addColorStop(0.5, rgbaC(pal.accent, 0.10 + 0.14 * lowLevel));
    gr.addColorStop(1, rgbaC(pal.accent, 0));
    ctx.fillStyle = gr;
    ctx.fillRect(left, horizonY - 18, spanW, 36);

    // ---- Stems topped with four-ray stars ----
    const xStart = left + 7;
    const xEnd = right - 7;
    const xSpan = xEnd - xStart;
    for (let i = 0; i < stemCount; i++) {
      const fx = stemCount > 1 ? xStart + (xSpan * i) / (stemCount - 1) : (xStart + xEnd) / 2;
      const lift = STAR_SPEC.lift[i] || 0;
      const e = STAR_SPEC.energy[i] || 0;
      const tw = STAR_SPEC.twinkle[i] || 0;
      const idle = 0.04 + 0.015 * Math.sin(time * 0.85 + i * 0.7);
      const norm = Math.max(0, Math.min(1, lift / STAR_SPEC.peak));
      const level = Math.min(1, idle + Math.pow(norm, 1.3) * 0.86 + Math.pow(norm, 3.4) * 0.12);
      const jitter = Math.sin(time * 1.6 + tw) * 1.2;
      const stemH = 12 + level * (maxH - 12) + jitter;
      const sway = Math.cos(time * 0.7 + i * 1.31) * (0.5 + 3.4 * level);
      const baseX = fx;
      const starX = baseX + sway;
      const starY = horizonY - stemH;
      const starR = 2.6 + 5.0 * Math.pow(level, 1.1) + 0.6 * Math.sin(time * (2.2 + (i % 5) * 0.3) + tw * 1.7);

      if (MOBILE_OPT) {
        ctx.strokeStyle = rgbaC(pal.accentSoft, 0.42 + 0.38 * level);
      } else {
        const sg = ctx.createLinearGradient(0, starY, 0, horizonY);
        sg.addColorStop(0, rgbaC(pal.accentGlow, 0.78));
        sg.addColorStop(0.55, rgbaC(pal.accentSoft, 0.30 + 0.22 * level));
        sg.addColorStop(1, rgbaC(pal.accent, 0.08 + 0.18 * lowLevel));
        ctx.strokeStyle = sg;
      }
      ctx.lineWidth = 1 + 0.55 * level;
      ctx.lineCap = "round";
      ctx.beginPath();
      ctx.moveTo(baseX, horizonY);
      ctx.quadraticCurveTo(baseX + sway * 0.35, horizonY - stemH * 0.55, starX, starY);
      ctx.stroke();

      ctx.fillStyle = rgbaC(pal.accentGlow, 0.42 + 0.4 * level);
      ctx.beginPath();
      ctx.arc(baseX, horizonY, 1.1 + 0.7 * level, 0, Math.PI * 2);
      ctx.fill();

      const twinkle = 0.72 + 0.28 * Math.sin(time * (1.1 + (i % 4) * 0.35) + tw * 2.1);
      const starAlpha = Math.min(1, (0.5 + 0.5 * level) * twinkle + 0.08 * e);
      const rot = Math.sin(time * 0.8 + tw) * 0.10 + sway * 0.01;
      drawFourRayStar(ctx, starX, starY, starR, starAlpha, rot, pal.accentGlow, pal.accent);
    }

    ctx.restore();

    // frame stroke (theme hairline + faint accent halo)
    ctx.strokeStyle = rgbaC(pal.accent, 0.16);
    ctx.lineWidth = 1.6;
    ctx.stroke(framePath);
    ctx.strokeStyle = rgbaC(pal.text, 0.22);
    ctx.lineWidth = 1;
    ctx.stroke(framePath);

    return true;
  }

  function scheduleSpectrumDraw() {
    if (MOBILE_OPT) return;
    if (document.hidden || state.view !== "now") return;
    if (state.spectrumRafId) return;
    const step = (nowTs) => {
      state.spectrumRafId = 0;
      if (document.hidden || state.view !== "now") return;
      const st = state.progress && state.progress.state;
      const minGap = MOBILE_OPT ? ((st === "playing" || st === "buffering") ? 42 : 80) : 33;
      if (lastSpectrumDrawTs && (nowTs - lastSpectrumDrawTs) < minGap) {
        state.spectrumRafId = window.requestAnimationFrame(step);
        return;
      }
      lastSpectrumDrawTs = nowTs;
      const keepGoing = drawSpectrum();
      if (keepGoing) {
        state.spectrumRafId = window.requestAnimationFrame(step);
      }
    };
    state.spectrumRafId = window.requestAnimationFrame(step);
  }

  // ---- Lyrics pane (LRCLIB via backend) ----

  function idleLyrics() {
    return { trackId: 0, state: "idle", title: "", artist: "", lines: [], match: null, offset: 0, searched: null };
  }

  function requestLyrics(track) {
    if (!track) return;
    const ly = state.lyrics || idleLyrics();
    if (Number(ly.trackId) === Number(track.id) && ly.state !== "idle") return;
    state.lyrics = {
      trackId: track.id,
      state: "loading",
      title: track.title || "",
      artist: track.artistName || "",
      lines: [],
      match: null,
      offset: 0,
      searched: null,
    };
    state.lyricsActiveIdx = -2;
    send("loadLyrics", {
      trackId: track.id,
      title: track.title || "",
      artist: track.artistName || "",
      durationSec: Number(track.durationMs || 0) / 1000,
      url: track.permalinkUrl || "",
    });
  }

  function renderLyricsBodyHtml(ly) {
    const st = (ly && ly.state) || "idle";
    if (st === "loading") {
      return `<div class="lyrics-status"><span class="lyrics-spinner" aria-hidden="true"></span>${escapeHtml(t("lyricsLoading"))}</div>
        <div class="lyrics-skeleton" aria-hidden="true">${"<span></span>".repeat(4)}</div>`;
    }
    if (st === "synced") {
      const lines = Array.isArray(ly.lines) ? ly.lines : [];
      return `<div class="lyrics-lines" id="lyricsLines">${lines.map((ln, i) => {
        const text = ln && ln.text ? escapeHtml(ln.text) : "♪";
        return `<button class="lyric-line${ln && ln.text ? "" : " is-gap"}" data-lyric-idx="${i}" data-lyric-time="${Number((ln && ln.time) || 0)}" type="button">${text}</button>`;
      }).join("")}</div>`;
    }
    if (st === "plain") {
      const lines = Array.isArray(ly.lines) ? ly.lines : [];
      return `<div class="lyrics-plain" id="lyricsPlain">${lines.map((ln) => (ln ? `<p>${escapeHtml(ln)}</p>` : `<div class="lyrics-plain-gap"></div>`)).join("")}</div>`;
    }
    if (st === "instrumental") {
      return `<div class="lyrics-status">${escapeHtml(t("lyricsInstrumental"))}</div>`;
    }
    if (st === "none") {
      const sq = ly.searched || {};
      const sub = sq.artist || sq.track
        ? `<span class="lyrics-sub">${escapeHtml(t("lyricsSearched"))}: ${escapeHtml(sq.artist || "")} — ${escapeHtml(sq.track || "")}</span>`
        : "";
      return `<div class="lyrics-status">${escapeHtml(t("lyricsNotFound"))}${sub}<button class="lyrics-ctl" id="btnLyricsRetry" type="button">${escapeHtml(t("lyricsRetry"))}</button></div>`;
    }
    if (st === "error") {
      return `<div class="lyrics-status is-error">${escapeHtml(t("lyricsError"))}<button class="lyrics-ctl" id="btnLyricsRetry" type="button">${escapeHtml(t("lyricsRetry"))}</button></div>`;
    }
    return `<div class="lyrics-status">${escapeHtml(t("lyricsLoading"))}</div>`;
  }

  function renderLyricsPanelHtml() {
    const ly = state.lyrics || idleLyrics();
    const st = ly.state || "idle";
    if (st === "idle") return "";
    const synced = st === "synced";
    const offset = Number(ly.offset || 0);
    const offsetTxt = `${offset > 0 ? "+" : ""}${offset.toFixed(1)}s`;
    return `<section class="now-lyrics-panel" id="nowLyricsPanel">
      <div class="lyrics-body" id="nowLyricsBody">${renderLyricsBodyHtml(ly)}</div>
      ${synced ? `
      <div class="lyrics-tools">
        <button class="lyrics-ctl" id="btnLyricsMinus" type="button" title="-0.5s">−0.5s</button>
        <span class="lyrics-offset" id="lyricsOffsetLabel">${offsetTxt}</span>
        <button class="lyrics-ctl" id="btnLyricsPlus" type="button" title="+0.5s">+0.5s</button>
        <button class="lyrics-ctl lyrics-follow${state.lyricsFollow ? " active" : ""}" id="btnLyricsFollow" type="button">${escapeHtml(t("lyricsFollow"))}</button>
      </div>` : ""}
    </section>`;
  }

  function bindLyricsPanel() {
    const panel = document.getElementById("nowLyricsPanel");
    if (!panel) return;
    const minus = document.getElementById("btnLyricsMinus");
    if (minus) minus.addEventListener("click", () => send("nudgeLyrics", { seconds: -0.5 }));
    const plus = document.getElementById("btnLyricsPlus");
    if (plus) plus.addEventListener("click", () => send("nudgeLyrics", { seconds: 0.5 }));
    const retry = document.getElementById("btnLyricsRetry");
    if (retry) {
      retry.addEventListener("click", () => {
        state.lyrics = { ...state.lyrics, state: "loading", lines: [] };
        refreshLyricsPanel();
        send("retryLyrics", {});
      });
    }
    const follow = document.getElementById("btnLyricsFollow");
    if (follow) {
      follow.addEventListener("click", () => {
        state.lyricsFollow = !state.lyricsFollow;
        try {
          window.localStorage.setItem("aswain_lyrics_follow", state.lyricsFollow ? "1" : "0");
        } catch (_) {}
        follow.classList.toggle("active", state.lyricsFollow);
        send("setLyricsFollow", { follow: state.lyricsFollow });
        if (state.lyricsFollow) {
          state.lyricsActiveIdx = -2;
          updateLyricsHighlight(true);
        }
      });
    }
    panel.querySelectorAll(".lyric-line").forEach((el) => {
      el.addEventListener("click", () => {
        const idx = Number(el.dataset.lyricIdx);
        const lines = (state.lyrics && state.lyrics.lines) || [];
        const ln = lines[idx];
        if (!ln) return;
        const target = Math.max(0, Number(ln.time || 0) + Number((state.lyrics && state.lyrics.offset) || 0));
        send("seek", { seconds: target });
      });
    });
  }

  function refreshLyricsPanel() {
    const main = document.getElementById("mainView");
    if (!main) return;
    const existing = document.getElementById("nowLyricsPanel");
    const html = renderLyricsPanelHtml();
    if (existing) {
      if (!html) {
        existing.remove();
        return;
      }
      existing.outerHTML = html;
    } else if (html) {
      const mainCol = main.querySelector(".now-main-col");
      if (!mainCol) return;
      const spectrum = mainCol.querySelector(".now-spectrum-panel");
      if (spectrum) spectrum.insertAdjacentHTML("afterend", html);
      else mainCol.insertAdjacentHTML("afterbegin", html);
    }
    bindLyricsPanel();
    state.lyricsActiveIdx = -2;
    updateLyricsHighlight(true);
  }

  function updateLyricsHighlight(force = false, instant = false) {
    if (state.view !== "now") return;
    const ly = state.lyrics;
    if (!ly || ly.state !== "synced") return;
    const box = document.getElementById("lyricsLines");
    if (!box) return;
    const lines = Array.isArray(ly.lines) ? ly.lines : [];
    if (!lines.length) return;
    const pos = Number((state.progress && state.progress.positionSec) || 0);
    const eff = pos - Number(ly.offset || 0);
    let idx = -1;
    let lo = 0, hi = lines.length - 1;
    while (lo <= hi) {
      const mid = (lo + hi) >> 1;
      if (Number((lines[mid] && lines[mid].time) || 0) <= eff) {
        idx = mid;
        lo = mid + 1;
      } else {
        hi = mid - 1;
      }
    }
    if (!force && idx === state.lyricsActiveIdx) return;
    state.lyricsActiveIdx = idx;
    const nodes = box.querySelectorAll(".lyric-line");
    nodes.forEach((el, i) => {
      el.classList.toggle("active", i === idx);
      el.classList.toggle("passed", i < idx);
    });
    if (idx >= 0 && nodes[idx] && state.lyricsFollow) {
      const el = nodes[idx];
      const target = el.offsetTop - box.clientHeight / 2 + el.offsetHeight / 2;
      const top = Math.max(0, Math.min(box.scrollHeight - box.clientHeight, target));
      if (instant || typeof box.scrollTo !== "function") box.scrollTop = top;
      else box.scrollTo({ top, behavior: "smooth" });
    }
  }

  let toastTimer = null;
  function updateStatusText() {
    const info = state.updateInfo || {};
    const ver = state.appVersion ? `v${String(state.appVersion).replace(/^v/i, "")}` : "";
    if (info.status === "checking") return t("updateChecking");
    if (info.status === "available") {
      return t("updateAvailableHint")
        .replace("{v}", `v${info.latestVersion || ""}`)
        .replace("{cur}", `v${info.currentVersion || state.appVersion || ""}`);
    }
    if (info.status === "downloading") {
      return t("updateDownloading").replace("{p}", String(Math.max(0, Math.min(100, Number(info.progress || 0)))));
    }
    if (info.status === "ready") return t("updateReadyHint");
    if (info.status === "installing") return t("updateInstalling");
    if (info.status === "current") return `${t("updateUpToDate")}${ver ? ` (${ver})` : ""}`;
    if (info.status === "error") return t("updateCheckFailed");
    return ver ? t("updateVersion").replace("{v}", ver) : "";
  }

  function updateActionHtml() {
    const info = state.updateInfo || {};
    if (info.status === "available") {
      return `<button class="btn-secondary btn-compact" id="btnUpdateDownload" type="button">${escapeHtml(t("downloadBtn"))}</button>`;
    }
    if (info.status === "downloading") {
      const label = t("updateDownloading").replace("{p}", String(Math.max(0, Math.min(100, Number(info.progress || 0)))));
      return `<button class="btn-secondary btn-compact" id="btnUpdateDownload" type="button" disabled>${escapeHtml(label)}</button>`;
    }
    if (info.status === "ready") {
      return `<button class="btn-secondary btn-compact" id="btnUpdateInstall" type="button">${escapeHtml(t("installUpdateBtn"))}</button>`;
    }
    if (info.status === "installing") {
      return `<button class="btn-secondary btn-compact" id="btnUpdateInstall" type="button" disabled>${escapeHtml(t("installUpdateBtn"))}</button>`;
    }
    return "";
  }

  function bindUpdateActionButtons() {
    const btnDownload = document.getElementById("btnUpdateDownload");
    if (btnDownload && !btnDownload.disabled && !btnDownload.dataset.bound) {
      btnDownload.dataset.bound = "1";
      btnDownload.addEventListener("click", () => {
        state.updateInfo = { ...state.updateInfo, status: "downloading", progress: 0 };
        refreshUpdateUi();
        send("downloadUpdate");
      });
    }
    const btnInstall = document.getElementById("btnUpdateInstall");
    if (btnInstall && !btnInstall.disabled && !btnInstall.dataset.bound) {
      btnInstall.dataset.bound = "1";
      btnInstall.addEventListener("click", () => {
        state.updateInfo = { ...state.updateInfo, status: "installing" };
        refreshUpdateUi();
        send("installUpdate");
      });
    }
  }

  function refreshUpdateUi() {
    const hint = document.getElementById("updateStatusHint");
    if (hint) hint.textContent = updateStatusText();
    const slot = document.getElementById("updateActionSlot");
    if (slot) slot.innerHTML = updateActionHtml();
    bindUpdateActionButtons();
  }

  function showToast(level, message, actionUrl = "", actionLabel = "", action = "openBrowserCheck") {
    if (!message) return;
    const stack = document.getElementById("toastStack");
    stack.innerHTML = "";
    const el = document.createElement("div");
    el.className = `toast ${level === "error" ? "error" : ""}`;
    const span = document.createElement("span");
    span.textContent = message;
    el.appendChild(span);
    if (actionUrl) {
      const btn = document.createElement("button");
      btn.className = "toast-action-btn";
      btn.type = "button";
      btn.textContent = actionLabel || t("browserCheckAction");
      btn.addEventListener("click", () => {
        stack.innerHTML = "";
        if (action === "downloadUpdate") {
          state.updateInfo = { ...state.updateInfo, status: "downloading", progress: 0 };
          if (state.view === "settings") refreshUpdateUi();
          send("downloadUpdate");
        } else {
          send("openBrowserCheck", { url: actionUrl });
        }
      });
      el.appendChild(btn);
    }
    stack.appendChild(el);
    if (toastTimer) clearTimeout(toastTimer);
    toastTimer = setTimeout(() => {
      stack.innerHTML = "";
    }, actionUrl ? 12000 : 3600);
  }

  function updateVolumeUi() {
    const pct = Math.round((state.settings.volume || 0) * 100);
    const volSlider = document.getElementById("volumeSlider");
    volSlider.value = String(pct);
    setRangePct(volSlider);
    document.getElementById("volumeLabel").textContent = `${state.settings.muted ? 0 : pct}%`;
    document.getElementById("iconVolOn").classList.toggle("hidden", Boolean(state.settings.muted));
    document.getElementById("iconVolOff").classList.toggle("hidden", !state.settings.muted);
    const mv = document.getElementById("miniVolumeSlider");
    if (mv) {
      mv.value = String(pct);
      setRangePct(mv);
    }
    const mOn = document.getElementById("miniIconVolOn");
    const mOff = document.getElementById("miniIconVolOff");
    if (mOn && mOff) {
      mOn.classList.toggle("hidden", Boolean(state.settings.muted));
      mOff.classList.toggle("hidden", !state.settings.muted);
    }
  }

  if (window.chrome && window.chrome.webview) {
    window.chrome.webview.addEventListener("message", (ev) => {
      const msg = ev.data;
      if (!msg || !msg.event) return;
      const p = msg.payload || {};

      switch (msg.event) {
        case "bootstrap":
          state.user = p.user || null;
          state.appVersion = p.appVersion || state.appVersion || "";
          state.djMixEnabled = Boolean(p.djMixEnabled);
          state.settings = { ...state.settings, ...(p.settings || {}) };
          state.lang = state.settings.language || "ru";
          applyTheme(state.settings.accentColor, state.settings.themeSurface);
          state.audioDevices = p.audioDevices || [];
          state.cacheBytes = p.cacheBytes || 0;
          state.dislikedTracks = new Set(p.dislikedIds || []);
          state.dislikedCount = Number(p.dislikedCount ?? state.dislikedTracks.size);
          {
            const navDjEl = document.getElementById("navDjMix");
            if (navDjEl) navDjEl.classList.toggle("hidden", !state.djMixEnabled);
          }
          applyStaticI18n();
          renderAccountBox();
          updateVolumeUi();
          updateDspUi();
          updateSidebarCounts();
          updateTopWaveBtn();
          updateWindowControlsUi();
          renderPlayerBar();
          renderMain();
          break;

        case "windowState":
          state.windowMaximized = Boolean(p.maximized);
          updateWindowControlsUi();
          break;

        case "miniModeUpdated":
          state.miniMode = Boolean(p.miniMode);
          document.body.classList.toggle("mini-mode", state.miniMode);
          const miniDeckEl = document.getElementById("miniDeck");
          if (miniDeckEl) miniDeckEl.classList.toggle("hidden", !state.miniMode);
          updateMiniDeck();
          setTimeout(() => {
            if (state.miniMode) {
              drawMiniWaveform();
            } else {
              drawWaveform();
              drawSpectrum();
            }
          }, 40);
          break;

        case "networkStatus":
          state.network = { ...state.network, ...p };
          if (state.view === "settings") renderMain();
          break;

        case "navAction":
          if (p.dir === "back") goBack();
          else if (p.dir === "forward") goForward();
          break;

        case "authModalState":
          state.authModalOpen = Boolean(p.open);
          renderAccountBox();
          if (state.view === "stream" || state.view === "likes" || state.view === "library") {
            renderMain();
          }
          break;

        case "authUpdated":
          state.user = p.user || null;
          state.authModalOpen = false;
          if (!state.user) {
            state.followedArtists = new Set();
            state.repostedTracks = new Set();
          }
          state.stream = { tracks: [], playlists: [], nextHref: "", loadedAt: 0, loading: false, error: "" };
          state.likes = { tracks: [], nextHref: "", loading: false, error: "" };
          state.library = { playlists: [], loading: false, error: "" };
          state.wave.loadedAt = 0;
          state.tasteDirty = true;
          renderAccountBox();
          if (state.view === "wave") {
            state.wave.tracks = [];
            state.wave.loading = true;
            state.tasteDirty = false;
            send("loadWave", {
              append: false,
              forceRefresh: true,
              seedTrackId: state.nowPlaying ? state.nowPlaying.id : 0,
              excludeIds: [],
            });
          } else if (state.user && state.view === "stream") {
            state.stream.loading = true;
            send("loadStream", { forceRefresh: true });
          } else if (state.user && state.view === "likes") {
            state.likes.loading = true;
            send("loadLikes", {});
          } else if (state.user && state.view === "library") {
            state.library.loading = true;
            send("loadLibrary");
          }
          renderMain();
          break;

        case "socialIdsSynced": {
          state.followedArtists = new Set(p.followedArtistIds || []);
          state.repostedTracks = new Set(p.repostedTrackIds || []);
          [
            state.discover.charts,
            state.wave.tracks,
            state.stream.tracks,
            state.history.tracks,
            state.search.tracks,
            state.related.tracks,
            state.queue.tracks,
            state.playlistDetail.data ? state.playlistDetail.data.tracks : null,
            state.artistDetail.tracks,
          ].forEach((list) => {
            if (!list) return;
            list.forEach((tr) => {
              tr.reposted = state.repostedTracks.has(tr.id);
            });
          });
          if (state.nowPlaying) {
            state.nowPlaying.reposted = state.repostedTracks.has(state.nowPlaying.id);
          }
          if (state.view === "now" || state.view === "artist") renderMain();
          break;
        }

        case "followUpdated": {
          const aid = Number(p.artistId || p.userId || 0);
          const followed = Boolean(p.followed);
          if (aid > 0) {
            if (followed) state.followedArtists.add(aid);
            else state.followedArtists.delete(aid);
            if (state.artistDetail.user && state.artistDetail.user.id === aid) {
              state.artistDetail.user.followed = followed;
            }
            document.querySelectorAll(`[data-follow-artist="${aid}"]`).forEach((btn) => {
              btn.classList.toggle("active", followed);
              btn.textContent = followed ? t("followingArtist") : t("follow");
            });
            const fBtn = document.getElementById("btnArtistFollow");
            if (fBtn && (!fBtn.dataset.followArtist || Number(fBtn.dataset.followArtist) === aid)) {
              fBtn.classList.toggle("active", followed);
              fBtn.textContent = followed ? t("followingBtn") : t("followBtn");
            }
            const nfBtn = document.getElementById("btnNowFollow");
            if (nfBtn && state.nowPlaying && state.nowPlaying.artistId === aid) {
              nfBtn.classList.toggle("active", followed);
              nfBtn.textContent = followed ? t("followingBtn") : t("followBtn");
            }
            state.tasteDirty = true;
            state.stream.loadedAt = 0;
          }
          break;
        }

        case "repostUpdated": {
          const tid = Number(p.trackId || 0);
          const reposted = Boolean(p.reposted);
          if (tid > 0) {
            if (reposted) state.repostedTracks.add(tid);
            else state.repostedTracks.delete(tid);
            if (state.nowPlaying && state.nowPlaying.id === tid) {
              state.nowPlaying.reposted = reposted;
              const repBtn = document.getElementById("btnNowRepost");
              if (repBtn) {
                repBtn.classList.toggle("active", reposted);
                repBtn.textContent = reposted ? t("reposted") : t("repost");
              }
            }
          }
          break;
        }

        case "dislikeUpdated": {
          const tid = Number(p.trackId || 0);
          const disliked = Boolean(p.disliked);
          if (tid > 0) {
            state.tasteDirty = true;
            if (disliked) {
              state.dislikedTracks.add(tid);
              state.wave.tracks = state.wave.tracks.filter((x) => x.id !== tid);
            } else {
              state.dislikedTracks.delete(tid);
            }
            document.querySelectorAll(`.track-row [data-act="dislike"][data-track-id="${tid}"]`).forEach((btn) => {
              btn.classList.toggle("active", disliked);
            });
          }
          if (p.dislikedCount !== undefined) state.dislikedCount = Number(p.dislikedCount);
          const pDis = document.getElementById("btnPlayerDislike");
          if (pDis && state.nowPlaying && state.nowPlaying.id === tid) {
            pDis.classList.toggle("active", disliked);
          }
          const mDis = document.getElementById("btnMiniDislike");
          if (mDis && state.nowPlaying && state.nowPlaying.id === tid) {
            mDis.classList.toggle("active", disliked);
          }
          const btnDis = document.getElementById("btnNowDislike");
          if (btnDis && state.nowPlaying && state.nowPlaying.id === tid) {
            btnDis.classList.toggle("active", disliked);
          }
          if (state.view === "wave" || state.view === "settings") {
            renderMain();
          }
          break;
        }

        case "dislikedCleared":
          state.dislikedTracks = new Set();
          state.dislikedCount = 0;
          document.querySelectorAll('.track-row [data-act="dislike"], #btnPlayerDislike, #btnMiniDislike, #btnNowDislike').forEach((btn) => {
            btn.classList.remove("active");
          });
          if (state.view === "settings") renderMain();
          break;

        case "likedIdsSynced": {
          const idSet = new Set(p.ids || []);
          updateAllTrackArrays(0, (tr) => {
            tr.liked = idSet.has(tr.id);
          });
          renderPlayerBar();
          syncAllLikedHeartsInDom(idSet);
          if (idSet.size > 0 && state.wave.basis === "charts") {
            state.tasteDirty = true;
            state.wave.loadedAt = 0;
            if (state.view === "wave") {
              state.wave.tracks = [];
              state.wave.loading = true;
              state.tasteDirty = false;
              renderMain();
              send("loadWave", {
                append: false,
                forceRefresh: true,
                seedTrackId: state.nowPlaying ? state.nowPlaying.id : 0,
                excludeIds: [],
              });
            }
          }
          break;
        }

        case "discoverLoaded":
          state.discover = {
            sections: p.sections || [],
            charts: p.charts || [],
            loading: false,
            error: p.error || "",
          };
          if (state.view === "discover" || state.view === "mixes") renderMain();
          else if (state.view === "dj") renderDjCrateListOnly();
          break;

        case "recentMixesLoaded":
          state.recentMixes = {
            mixes: p.mixes || [],
            loading: false,
          };
          if (state.view === "discover" && !state.discover.loading) {
            renderMain();
          } else if (state.view === "mixes" && !state.discover.loading) {
            renderMain();
          }
          break;

        case "tasteProfileUpdated":
          state.tasteProfile = {
            updatedAtSec: p.updatedAtSec || 0,
            nextRefreshSec: p.nextRefreshSec || 0,
            intervalHours: p.intervalHours || 12,
            artists: Array.isArray(p.artists) ? p.artists : [],
            genres: Array.isArray(p.genres) ? p.genres : [],
          };
          if (state.view === "wave") renderMain();
          break;

        case "customMixesUpdated":
          state.mixLab.savedMixes = p.savedMixes || [];
          state.mixLab.mixHistory = p.mixHistory || [];
          if (!state.mixLab.activeMix) {
            state.mixLab.activeMix = state.mixLab.mixHistory[0] || state.mixLab.savedMixes[0] || null;
          } else {
            const aid = state.mixLab.activeMix.id;
            const refreshed = state.mixLab.savedMixes.find((x) => x.id === aid)
              || state.mixLab.mixHistory.find((x) => x.id === aid);
            if (refreshed) state.mixLab.activeMix = refreshed;
          }
          if (state.view === "mixlab") renderMain();
          break;

        case "mixCandidatesLoaded":
          state.mixLab.candidates = p.tracks || [];
          state.mixLab.candidatesLoading = false;
          if (state.view === "mixlab") renderMain();
          break;

        case "customMixGenerated":
          state.mixLab.loading = false;
          if (p.mix) {
            state.mixLab.activeMix = p.mix;
            state.mixLab.seeds = [...(p.mix.seeds || [])];
          }
          if (state.view === "mixlab") renderMain();
          break;

        case "streamLoaded":
          state.stream.tracks = p.append ? [...state.stream.tracks, ...(p.tracks || [])] : p.tracks || [];
          state.stream.playlists = p.append ? [...state.stream.playlists, ...(p.playlists || [])] : p.playlists || [];
          state.stream.nextHref = p.nextHref || "";
          state.stream.error = p.error || "";
          if (!p.append) state.stream.loadedAt = Date.now();
          state.stream.loading = false;
          if (state.view === "stream") renderMain();
          break;

        case "waveLoaded": {
          const incoming = p.tracks || [];
          if (p.append) {
            const seen = new Set(state.wave.tracks.map((tr) => tr.id));
            const uniqueNew = incoming.filter((tr) => !seen.has(tr.id));
            state.wave.tracks = [...state.wave.tracks, ...uniqueNew].slice(-120);
            if (Array.isArray(p.tasteArtists) && p.tasteArtists.length > 0) state.wave.tasteArtists = p.tasteArtists;
            if (Array.isArray(p.tasteGenres) && p.tasteGenres.length > 0) state.wave.tasteGenres = p.tasteGenres;
          } else {
            state.wave.tracks = incoming;
            state.wave.tasteArtists = Array.isArray(p.tasteArtists) ? p.tasteArtists : [];
            state.wave.tasteGenres = Array.isArray(p.tasteGenres) ? p.tasteGenres : [];
            state.wave.loadedAt = Date.now();
            state.tasteDirty = false;
          }
          if (p.basis) state.wave.basis = p.basis;
          state.wave.error = p.error || "";
          state.wave.loading = false;
          if (state.view === "wave") renderMain();
          else if (state.view === "dj") renderDjCrateListOnly();
          break;
        }

        case "likesLoaded":
          state.likes.tracks = p.append ? [...state.likes.tracks, ...(p.tracks || [])] : p.tracks || [];
          state.likes.nextHref = p.nextHref || "";
          state.likes.loading = false;
          updateSidebarCounts();
          if (state.view === "likes") renderMain();
          else if (state.view === "dj") renderDjCrateListOnly();
          break;

        case "libraryLoaded":
          state.library = { playlists: p.playlists || [], loading: false, error: p.error || "" };
          updateSidebarCounts();
          if (!document.getElementById("playlistModal").classList.contains("hidden")) {
            renderPlaylistModalList();
          }
          if (state.view === "library") renderMain();
          if (state.playlistModalTrack) renderPlaylistModalList();
          break;

        case "playlistCreated":
          if (p.playlist) {
            state.library.playlists = [p.playlist, ...state.library.playlists.filter((x) => x.id !== p.playlist.id)];
            updateSidebarCounts();
            if (state.view === "library") renderMain();
            if (state.playlistModalTrack) renderPlaylistModalList();
          }
          break;

        case "playlistDeleted":
          if (p.playlistId) {
            state.library.playlists = state.library.playlists.filter((x) => x.id !== p.playlistId);
            updateSidebarCounts();
            if (state.view === "playlist" && state.playlistDetail.data && state.playlistDetail.data.id === p.playlistId) {
              state.playlistDetail = { data: null, loading: false, error: "" };
              applyRoute({ view: "library" }, true);
            } else if (state.view === "library") {
              renderMain();
            }
          }
          break;

        case "historyLoaded":
          state.history = { tracks: p.tracks || [], loading: false, error: p.error || "" };
          updateSidebarCounts();
          if (state.view === "history") renderMain();
          else if (state.view === "discover" && !state.discover.loading) updateDiscoverRecentPanelsInPlace();
          else if (state.view === "dj") renderDjCrateListOnly();
          break;

        case "offlineLoaded":
          state.offline = { tracks: p.tracks || [], totalBytes: p.totalBytes || 0, loading: false };
          updateSidebarCounts();
          if (state.view === "offline") renderMain();
          break;

        case "offlineTrackChanged":
          updateAllTrackArrays(p.trackId, (tr) => {
            tr.offlineCached = Boolean(p.offline);
          });
          syncOfflineStateInDom(p.trackId, Boolean(p.offline));
          break;

        case "statsLoaded":
          state.stats = {
            totalPlays: p.totalPlays || 0,
            totalDurationMs: p.totalDurationMs || 0,
            uniqueTracks: p.uniqueTracks || 0,
            uniqueArtists: p.uniqueArtists || 0,
            topTracks: p.topTracks || [],
            topArtists: p.topArtists || [],
            topMixes: p.topMixes || [],
            loading: false,
          };
          if (state.view === "stats") renderMain();
          break;

        case "playlistLoaded":
          if (p.playlist) {
            state.playlistDetail = { data: p.playlist, loading: false, error: p.error || "" };
          } else {
            state.playlistDetail.loading = false;
            state.playlistDetail.error = p.error || "";
          }
          if (state.view === "playlist") {
            reportUiContextNow();
            renderMain();
          }
          break;

        case "artistLoaded":
          if (p.user && p.user.id && p.followed !== undefined) {
            if (p.followed) state.followedArtists.add(p.user.id);
            else state.followedArtists.delete(p.user.id);
          }
          state.artistDetail = {
            user: p.user || null,
            tracks: p.tracks || [],
            playlists: p.playlists || [],
            loading: false,
            error: p.error || "",
          };
          if (state.view === "artist") {
            reportUiContextNow();
            renderMain();
          }
          break;

        case "urlResolved":
          if (p.kind === "track" && p.track) {
            navigateTo("now");
          } else if (p.kind === "playlist" && p.playlist) {
            openPlaylist(p.playlist, true);
          } else if (p.kind === "user" && p.user && p.user.id) {
            openArtist(p.user.id, true);
          }
          break;

        case "relatedLoaded":
          if (state.nowPlaying && p.trackId === state.nowPlaying.id) {
            state.related = { trackId: p.trackId, tracks: p.tracks || [], loading: false };
            if (state.view === "now") renderMain();
          }
          break;

        case "trackDetailLoaded":
          if (p.track && state.nowPlaying && p.track.id === state.nowPlaying.id) {
            if (p.artistFollowed !== undefined && p.track.artistId > 0) {
              if (p.artistFollowed) state.followedArtists.add(p.track.artistId);
              else state.followedArtists.delete(p.track.artistId);
            }
            state.nowPlaying = { ...state.nowPlaying, ...p.track };
            renderPlayerBar();
            if (state.view === "now") renderMain();
          }
          break;

        case "commentsLoaded":
          if (state.nowPlaying && p.trackId === state.nowPlaying.id) {
            state.comments = {
              trackId: p.trackId,
              items: p.append ? [...state.comments.items, ...(p.comments || [])] : (p.comments || []),
              nextHref: p.nextHref || "",
              loading: false,
              error: p.error || "",
            };
            if (state.view === "now") renderMain();
          }
          break;

        case "repostUpdated":
          if (p.reposted) state.repostedTracks.add(p.trackId);
          else state.repostedTracks.delete(p.trackId);
          updateAllTrackArrays(p.trackId, (tr) => {
            tr.reposted = Boolean(p.reposted);
          });
          syncRepostStateInDom(p.trackId, Boolean(p.reposted));
          break;

        case "commentAdded":
          if (state.nowPlaying && p.trackId === state.nowPlaying.id && p.comment) {
            if (state.comments.trackId !== p.trackId) {
              state.comments = { trackId: p.trackId, items: [], nextHref: "", loading: false, error: "" };
            }
            state.comments.items = [p.comment, ...state.comments.items];
            state.nowPlaying.commentCount = (state.nowPlaying.commentCount || 0) + 1;
            if (state.view === "now") renderMain();
          }
          break;

        case "commentPostFailed": {
          const sendBtn = document.getElementById("btnSubmitComment");
          if (sendBtn) sendBtn.disabled = false;
          break;
        }

        case "commentDeleted":
          if (state.nowPlaying && p.trackId === state.nowPlaying.id && p.commentId) {
            state.comments.items = state.comments.items.filter((c) => c.id !== p.commentId);
            if (state.nowPlaying.commentCount > 0) state.nowPlaying.commentCount -= 1;
            if (state.view === "now") renderMain();
          }
          break;
        case "searchLoaded":
          state.search.tracks = p.append ? [...state.search.tracks, ...(p.tracks || [])] : p.tracks || [];
          state.search.playlists = p.append ? [...state.search.playlists, ...(p.playlists || [])] : p.playlists || [];
          state.search.users = p.append ? [...state.search.users, ...(p.users || [])] : p.users || [];
          state.search.nextHref = p.nextHref || "";
          state.search.loading = false;
          state.dj.searchLoading = false;
          if (state.view === "search") {
            reportUiContextNow();
            renderMain();
          } else if (state.view === "dj") {
            renderDjCrateListOnly();
          }
          break;

        case "searchSuggestionsLoaded": {
          suggestState.busy = false;
          const cur = searchInputEl ? searchInputEl.value.trim() : "";
          if (p.query === cur && document.activeElement === searchInputEl) {
            renderSearchSuggestions(Array.isArray(p.suggestions) ? p.suggestions : [], cur);
          }
          if (suggestState.pending && suggestState.pending !== p.query) {
            const nextQ = suggestState.pending;
            suggestState.pending = "";
            scheduleSearchSuggestions(nextQ, 0);
          } else {
            suggestState.pending = "";
          }
          break;
        }

        case "queueUpdated":
          state.queue = p;
          if (p.context !== undefined) state.playbackContext = p.context || null;
          renderQueue();
          renderPlayerBar();
          updateTopWaveBtn();
          if (state.view === "discover" || state.view === "playlist" || state.view === "library") {
            syncPlayingStateInDom();
          }
          break;

        case "nowPlaying": {
          state.dj.active = false;
          state.dj.decks[0].playing = false;
          state.dj.decks[1].playing = false;
          const prevId = state.nowPlaying ? state.nowPlaying.id : 0;
          state.nowPlaying = p.track || null;
          state.isSnipped = Boolean(p.isSnipped);
          if (Number(state.lyrics && state.lyrics.trackId) !== Number(state.nowPlaying ? state.nowPlaying.id : 0)) {
            state.lyrics = idleLyrics();
            state.lyricsActiveIdx = -2;
          }
          if (p.codecLabel !== undefined) state.codecLabel = p.codecLabel;
          if (p.context !== undefined) state.playbackContext = p.context || null;
          if (!state.nowPlaying) {
            state.waveform = [];
            state.waveformTrackId = 0;
            state.progress = { state: "idle", positionSec: 0, durationSec: 0, bufferedSec: 0, errorMessage: "" };
          } else {
            if (state.waveformTrackId !== state.nowPlaying.id) {
              state.waveform = [];
            }
            if (prevId !== state.nowPlaying.id) {
              state.descExpanded = false;
              state.tasteDirty = true;
              if (!isAudioActivelyPlaying()) {
                state.progress = { ...state.progress, state: "buffering", errorMessage: "" };
              }
              state.history.tracks = [
                state.nowPlaying,
                ...state.history.tracks.filter((x) => x.id !== state.nowPlaying.id),
              ].slice(0, 60);
              updateSidebarCounts();
            }
          }
          renderPlayerBar();
          updateTopWaveBtn();
          if (state.view === "now" && state.nowPlaying && prevId !== state.nowPlaying.id) {
            state.related = { trackId: state.nowPlaying.id, tracks: [], loading: true };
            state.comments = { trackId: state.nowPlaying.id, items: [], nextHref: "", loading: true, error: "" };
            send("loadTrackExtras", { trackId: state.nowPlaying.id });
            renderMain();
          } else if (state.view === "now" && !state.nowPlaying) {
            renderMain();
          } else if (state.view === "history" && prevId !== (state.nowPlaying ? state.nowPlaying.id : 0)) {
            renderMain();
          } else if (state.view === "discover" && prevId !== (state.nowPlaying ? state.nowPlaying.id : 0) && !state.discover.loading) {
            if (!updateDiscoverRecentPanelsInPlace()) syncPlayingStateInDom();
          } else {
            syncPlayingStateInDom();
          }
          break;
        }

        case "waveformLoaded":
          if (state.nowPlaying && p.trackId === state.nowPlaying.id) {
            state.waveformTrackId = p.trackId;
            state.waveform = p.samples || [];
            drawWaveform();
          }
          break;

        case "playbackProgress": {
          const prevSt = state.progress.state;
          const wasActive = prevSt === "playing" || prevSt === "buffering";
          const nowActive = p.state === "playing" || p.state === "buffering";
          state.progress = p;
          renderPlayerBar();
          const ctl = document.getElementById("commentTimeLabel");
          if (ctl) ctl.textContent = formatTime(p.positionSec || 0);
          updateLyricsHighlight(false);
          if (wasActive !== nowActive) {
            syncPlayingStateInDom();
          }
          break;
        }

        case "likeUpdated": {
          const liked = Boolean(p.liked);
          const updatedId = Number(p.trackId);
          updateAllTrackArrays(updatedId, (tr) => {
            tr.liked = liked;
          });
          likePendingPrev.delete(updatedId);

          if (liked) {
            if (p.track && !state.likes.tracks.some((x) => x.id === updatedId)) {
              state.likes.tracks = [{ ...p.track, liked: true }, ...state.likes.tracks];
            } else {
              state.likes.tracks.forEach((tr) => {
                if (tr.id === updatedId) tr.liked = true;
              });
            }
          } else {
            state.likes.tracks = state.likes.tracks.filter((tItem) => tItem.id !== updatedId);
          }

          state.pendingLikes.delete(updatedId);
          syncLikePendingInDom(updatedId, false);
          renderPlayerBar();
          syncLikeStateInDom(updatedId, liked);
          if (state.view === "likes") renderMain();
          updateSidebarCounts();
          state.tasteDirty = true;
          break;
        }

        case "likeFailed": {
          const failedId = Number(p.trackId || 0);
          if (failedId) {
            const prev = likePendingPrev.has(failedId) ? likePendingPrev.get(failedId) : !trackIdLikedState(failedId);
            settlePendingLike(failedId, prev, true);
          }
          break;
        }

        case "dspUpdated":
          state.settings.boostPercent = p.boostPercent ?? state.settings.boostPercent;
          state.settings.eqPreset = p.eqPreset || state.settings.eqPreset;
          if (Array.isArray(p.eqBands) && p.eqBands.length === 10) state.settings.eqBands = p.eqBands;
          if (p.playbackSpeed !== undefined) state.settings.playbackSpeed = p.playbackSpeed;
          if (p.preservePitch !== undefined) state.settings.preservePitch = Boolean(p.preservePitch);
          if (p.reverbPercent !== undefined) state.settings.reverbPercent = p.reverbPercent;
          if (p.normalizeVolume !== undefined) state.settings.normalizeVolume = Boolean(p.normalizeVolume);
          if (p.crossfadeSeconds !== undefined) state.settings.crossfadeSeconds = p.crossfadeSeconds;
          updateDspUi();
          if (state.view === "settings") {
            const chkN = document.getElementById("chkNormalizeVolume");
            if (chkN) chkN.checked = Boolean(state.settings.normalizeVolume);
            const selCf = document.getElementById("selCrossfade");
            if (selCf) selCf.value = String(state.settings.crossfadeSeconds || 0);
          }
          break;

        case "djDeckLoading": {
          const idx = Number(p.deck || 0);
          const d = state.dj.decks[idx];
          if (d) {
            d.loading = true;
            d.error = "";
            if (p.track && p.track.id) d.track = p.track;
            if (state.view === "dj") renderMain();
          }
          break;
        }

        case "djDeckReady": {
          const idx = Number(p.deck || 0);
          const d = state.dj.decks[idx];
          if (d) {
            state.dj.active = true;
            d.loaded = true;
            d.loading = false;
            d.error = "";
            if (p.track) d.track = p.track;
            d.codecLabel = p.codecLabel || "";
            d.bpm = Number(p.bpm || 122);
            d.bpmSource = p.bpmSource || "";
            d.waveform = Array.isArray(p.waveform) ? p.waveform : [];
            d.durationSec = Number(p.durationSec || (d.track ? (d.track.durationMs || 0) / 1000 : 0));
            d.positionSec = 0;
            d.cueSec = 0;
            d.syncPosSec = 0;
            d.syncPerf = performance.now();
            pushDjDeckMixer(idx);
            send("djDeckTempo", { deck: idx, tempoRatio: d.tempoRatio, preservePitch: d.preservePitch });
            if (state.view === "dj") renderMain();
          }
          break;
        }

        case "djDeckError": {
          const idx = Number(p.deck || 0);
          const d = state.dj.decks[idx];
          if (d) {
            d.loading = false;
            d.playing = false;
            d.error = p.error || "Audio unavailable";
            showToast("error", d.error);
            if (state.view === "dj") renderMain();
          }
          break;
        }

        case "djProgress": {
          state.dj.active = Boolean(p.active);
          const pairs = [[0, p.deckA], [1, p.deckB]];
          let flippedPlay = false;
          for (const [idx, src] of pairs) {
            if (!src) continue;
            const d = state.dj.decks[idx];
            const prevPlaying = d.playing;
            d.loaded = Boolean(src.loaded);
            d.playing = Boolean(src.playing);
            d.positionSec = Number(src.positionSec || 0);
            if (src.durationSec > 0) d.durationSec = Number(src.durationSec);
            d.bufferedSec = Number(src.bufferedSec || 0);
            d.cueSec = Number(src.cueSec || 0);
            d.vuLevel = Number(src.vuLevel || 0);
            if (src.errorMessage) d.error = src.errorMessage;
            d.syncPosSec = d.positionSec;
            d.syncPerf = performance.now();
            if (prevPlaying !== d.playing) flippedPlay = true;
          }
          if (state.view === "dj") {
            if (flippedPlay) renderMain();
            else syncDjDynamicDom();
            if (state.dj.decks[0].playing || state.dj.decks[1].playing) {
              ensureDjRafLoop();
            }
          }
          break;
        }

        case "spectrumUpdated":
          if (Array.isArray(p.bars) && p.bars.length > 0) {
            state.spectrumTarget = p.bars;
            if (state.view === "now") scheduleSpectrumDraw();
          }
          break;

        case "updateCheckResult": {
          const info = {
            status: p.status || "error",
            currentVersion: p.currentVersion || state.appVersion || "",
            latestVersion: p.latestVersion || "",
            url: p.url || "https://github.com/0kVoid/aswain/releases/tag/aswain",
            downloadUrl: p.downloadUrl || "",
            downloadSize: Number(p.downloadSize || 0),
            progress: 0,
          };
          state.updateInfo = info;
          if (info.currentVersion) state.appVersion = info.currentVersion;
          if (state.view === "settings") renderMain();
          if (p.manual) {
            if (info.status === "error") showToast("error", t("updateCheckFailed"));
            else if (info.status === "current") showToast("info", t("updateUpToDate"));
          }
          break;
        }

        case "updateDownloadState": {
          const st = p.status || "error";
          const prev = state.updateInfo || {};
          if (st === "downloading") {
            state.updateInfo = {
              ...prev,
              status: "downloading",
              progress: Math.max(0, Math.min(100, Number(p.progress || 0))),
            };
          } else if (st === "ready") {
            state.updateInfo = { ...prev, status: "ready", progress: 100 };
          } else if (st === "installing") {
            state.updateInfo = { ...prev, status: "installing", progress: 100 };
          } else {
            state.updateInfo = { ...prev, status: "available", progress: 0 };
            showToast("error", t("updateDownloadFailed"));
          }
          if (state.view === "settings") refreshUpdateUi();
          break;
        }

        case "updateAvailable":
          if (p.version && state.updateSeenVersion !== String(p.version)) {
            state.updateSeenVersion = String(p.version);
            showToast(
              "info",
              t("updateToast").replace("{v}", `v${String(p.version)}`),
              p.downloadUrl || "update",
              t("downloadBtn"),
              "downloadUpdate"
            );
          }
          break;

        case "lyricsUpdated":
          if (state.view === "now" && state.nowPlaying && Number(p.trackId) === Number(state.nowPlaying.id)) {
            const prevState = state.lyrics ? state.lyrics.state : "idle";
            state.lyrics = {
              trackId: p.trackId || 0,
              state: p.state || "idle",
              title: p.title || "",
              artist: p.artist || "",
              lines: Array.isArray(p.lines) ? p.lines : [],
              match: p.match || null,
              offset: Number(p.offset || 0),
              searched: p.searched || null,
            };
            if (prevState !== state.lyrics.state || state.lyrics.state !== "synced" || state.lyrics.offset !== undefined) {
              state.lyricsActiveIdx = -2;
              refreshLyricsPanel();
            }
          }
          break;

        case "settingsUpdated":
          state.settings = { ...state.settings, ...p };
          applyTheme(state.settings.accentColor, state.settings.themeSurface);
          if (state.settings.language && state.settings.language !== state.lang) {
            state.lang = state.settings.language;
            applyStaticI18n();
            renderAccountBox();
          }
          updateVolumeUi();
          updateDspUi();
          if (state.view === "settings") renderMain();
          break;

        case "cacheStats":
          state.cacheBytes = p.bytes || 0;
          if (state.view === "settings") renderMain();
          break;

        case "toast":
          showToast(p.level || "info", p.message || "", p.actionUrl || "");
          break;
      }
    });
  }

  // Smooth inertial wheel scrolling for desktop panels (+ velocity-based motion blur)
  function attachSmoothWheelScroll(el, strength = 1, blur = false) {
    if (!el) return;
    el.style.scrollBehavior = "auto";
    let target = el.scrollTop;
    let current = el.scrollTop;
    let rafId = 0;
    let animating = false;
    let lastTs = 0;
    const clearBlur = () => {
      if (!blur) return;
      el.classList.remove("is-smooth-scrolling");
      el.style.removeProperty("--scroll-blur");
    };
    const maxScroll = () => Math.max(0, el.scrollHeight - el.clientHeight);
    const tick = (ts) => {
      const dt = Math.min(0.05, lastTs ? (ts - lastTs) / 1000 : 0.016);
      lastTs = ts;
      const prev = current;
      const ease = 1 - Math.exp(-dt * 9.5);
      current += (target - current) * ease;
      if (Math.abs(target - current) < 0.35) {
        current = target;
        animating = false;
        rafId = 0;
        lastTs = 0;
        el.scrollTop = current;
        clearBlur();
        return;
      }
      el.scrollTop = current;
      if (blur) {
        const velocity = Math.abs(current - prev) / Math.max(dt, 0.001);
        const blurPx = Math.min(6, velocity / 360);
        if (blurPx > 0.08) {
          el.classList.add("is-smooth-scrolling");
          el.style.setProperty("--scroll-blur", blurPx.toFixed(2) + "px");
        } else {
          clearBlur();
        }
      }
      rafId = requestAnimationFrame(tick);
    };
    el.addEventListener("wheel", (e) => {
      if (e.ctrlKey || e.defaultPrevented) return;
      if (Math.abs(e.deltaX) > Math.abs(e.deltaY)) return;
      const max = maxScroll();
      if (max <= 0) return;
      let dy = e.deltaY;
      if (e.deltaMode === 1) dy *= 18;
      else if (e.deltaMode === 2) dy *= el.clientHeight;
      if (!dy) return;
      e.preventDefault();
      if (!animating) {
        target = el.scrollTop;
        current = el.scrollTop;
      }
      target = Math.max(0, Math.min(max, target + dy * 1.22 * strength));
      animating = true;
      if (!rafId) {
        lastTs = 0;
        rafId = requestAnimationFrame(tick);
      }
    }, { passive: false });
    el.addEventListener("scroll", () => {
      if (!animating) target = current = el.scrollTop;
    }, { passive: true });
    const stop = () => {
      if (rafId) cancelAnimationFrame(rafId);
      rafId = 0;
      animating = false;
      lastTs = 0;
      clearBlur();
      target = current = el.scrollTop;
    };
    el.addEventListener("mousedown", stop, { passive: true });
    new MutationObserver(stop).observe(el, { childList: true });
  }
  if (!MOBILE_OPT) {
    attachSmoothWheelScroll(document.getElementById("mainView"), 1, true);
    attachSmoothWheelScroll(document.querySelector(".nav-scroll"));
  }

  // Frameless Win11 Window Drag, Top-Resize & Titlebar Controls
  document.getElementById("winTopEdge").addEventListener("mousedown", (e) => {
    if (e.button === 0) {
      e.preventDefault();
      send("winResizeTop");
    }
  });
  document.querySelectorAll("[data-win-drag]").forEach((bar) => {
    bar.addEventListener("mousedown", (e) => {
      if (e.button !== 0 || e.target.closest(".no-drag, button, input, select, a")) return;
      if (e.detail === 2) {
        send("winToggleMaximize");
      } else {
        send("winStartDrag");
      }
    });
  });
  document.getElementById("btnWinMini").addEventListener("click", () => send("toggleMiniMode"));
  document.getElementById("btnWinMin").addEventListener("click", () => send("winMinimize"));
  document.getElementById("btnWinMax").addEventListener("click", () => send("winToggleMaximize"));
  document.getElementById("btnWinClose").addEventListener("click", () => send("winClose"));

  // Mini-Player Deck Controls
  document.getElementById("btnMiniExpand").addEventListener("click", () => send("toggleMiniMode"));
  document.getElementById("btnMiniClose").addEventListener("click", () => send("winMinimize"));
  document.getElementById("btnMiniPlayPause").addEventListener("click", () => send("togglePlayPause"));
  document.getElementById("btnMiniNext").addEventListener("click", () => send("nextTrack"));
  document.getElementById("btnMiniPrev").addEventListener("click", () => send("prevTrack"));
  document.getElementById("btnMiniLike").addEventListener("click", () => {
    if (state.nowPlaying) requestToggleLike(state.nowPlaying.id, !state.nowPlaying.liked);
  });
  document.getElementById("btnMiniDislike").addEventListener("click", () => {
    if (state.nowPlaying) {
      send("dislikeTrack", { trackId: state.nowPlaying.id, disliked: !state.dislikedTracks.has(state.nowPlaying.id) });
    }
  });
  document.getElementById("btnMiniMute").addEventListener("click", () => {
    state.settings.muted = !state.settings.muted;
    send("setMuted", { muted: state.settings.muted });
    updateVolumeUi();
  });
  document.getElementById("miniVolumeSlider").addEventListener("input", (e) => {
    const vol = Number(e.target.value) / 100;
    state.settings.volume = vol;
    state.settings.muted = false;
    send("setMuted", { muted: false });
    send("setVolume", { volume: vol });
    updateVolumeUi();
  });
  const miniProgressWrap = document.getElementById("miniProgressWrap");
  miniProgressWrap.addEventListener("mousemove", (e) => {
    const r = getWaveRatioForWrap(miniProgressWrap, e.clientX);
    state.miniHoverRatio = r;
    if (state.draggingMiniWaveform) {
      seekToRatio(r);
    } else {
      drawMiniWaveform();
    }
  });
  miniProgressWrap.addEventListener("mouseleave", () => {
    state.miniHoverRatio = null;
    drawMiniWaveform();
  });
  miniProgressWrap.addEventListener("mousedown", (e) => {
    if (e.button !== 0 || !state.nowPlaying) return;
    state.draggingMiniWaveform = true;
    seekToRatio(getWaveRatioForWrap(miniProgressWrap, e.clientX));
  });

  // Static UI Event Bindings
  document.querySelectorAll(".nav-item[data-view]").forEach((btn) => {
    btn.addEventListener("click", () => navigateTo(btn.dataset.view));
  });
  document.getElementById("btnBrandHome").addEventListener("click", () => navigateTo("discover"));
  (() => {
    const shellEl = document.getElementById("appShell");
    const toggleBtn = document.getElementById("btnToggleSidebar");
    const lsKey = "soundline_sidebar_collapsed";
    if (shellEl && localStorage.getItem(lsKey) === "1") {
      shellEl.classList.add("sidebar-collapsed");
    }
    if (toggleBtn && shellEl) {
      toggleBtn.addEventListener("click", () => {
        const collapsed = shellEl.classList.toggle("sidebar-collapsed");
        try { localStorage.setItem(lsKey, collapsed ? "1" : "0"); } catch {}
      });
    }
  })();

  // Mouse 4 / Mouse 5 back/forward navigation
  window.addEventListener("mousedown", (e) => {
    if (e.button === 3) {
      e.preventDefault();
      goBack();
    } else if (e.button === 4) {
      e.preventDefault();
      goForward();
    }
  });
  window.addEventListener("popstate", (e) => {
    const idx = e.state && typeof e.state.idx === "number" ? e.state.idx : 0;
    if (idx >= 0 && idx < state.routeStack.length && idx !== state.routeIndex) {
      state.routeIndex = idx;
      applyRoute(state.routeStack[idx], false, true);
    }
  });
  if (window.history && window.history.replaceState) {
    window.history.replaceState({ idx: 0 }, "", "#discover");
  }

  // Search suggestions (SoundCloud query autocomplete)
  const searchFormEl = document.getElementById("searchForm");
  const searchInputEl = document.getElementById("searchInput");
  const searchSuggestEl = document.createElement("div");
  searchSuggestEl.id = "searchSuggest";
  searchSuggestEl.className = "search-suggest hidden";
  searchSuggestEl.setAttribute("role", "listbox");
  searchSuggestEl.setAttribute("aria-label", "Search suggestions");
  document.body.appendChild(searchSuggestEl);

  const suggestState = {
    items: [],
    activeIndex: -1,
    query: "",
    lastSent: "",
    busy: false,
    pending: "",
    timer: 0,
  };

  function positionSearchSuggest() {
    if (!searchFormEl || searchSuggestEl.classList.contains("hidden")) return;
    const rect = searchFormEl.getBoundingClientRect();
    const vv = window.visualViewport;
    const viewW = vv ? vv.width : window.innerWidth;
    const viewH = vv ? vv.height : window.innerHeight;
    const maxW = Math.max(220, Math.min(rect.width, viewW - 16));
    const left = Math.max(8, Math.min(rect.left, viewW - maxW - 8));
    const top = Math.min(rect.bottom + 8, viewH - 120);
    searchSuggestEl.style.left = `${Math.round(left)}px`;
    searchSuggestEl.style.top = `${Math.round(top)}px`;
    searchSuggestEl.style.width = `${Math.round(maxW)}px`;
    searchSuggestEl.style.maxHeight = `${Math.max(120, Math.min(360, viewH - top - 16))}px`;
  }

  function hideSearchSuggest() {
    if (!searchSuggestEl) return;
    searchSuggestEl.classList.add("hidden");
    searchSuggestEl.innerHTML = "";
    suggestState.items = [];
    suggestState.activeIndex = -1;
    suggestState.query = "";
    if (searchInputEl) searchInputEl.setAttribute("aria-expanded", "false");
  }

  function highlightSuggestion(text, q) {
    const idx = q ? text.toLowerCase().indexOf(q.toLowerCase()) : -1;
    if (idx < 0) return escapeHtml(text);
    return (
      escapeHtml(text.slice(0, idx)) +
      "<mark>" + escapeHtml(text.slice(idx, idx + q.length)) + "</mark>" +
      escapeHtml(text.slice(idx + q.length))
    );
  }

  function renderSearchSuggestions(items, q) {
    const list = (Array.isArray(items) ? items : [])
      .filter((s) => typeof s === "string" && s.trim())
      .slice(0, 8);
    if (!list.length) {
      hideSearchSuggest();
      return;
    }
    suggestState.items = list;
    suggestState.activeIndex = -1;
    suggestState.query = q;
    searchSuggestEl.innerHTML = list.map((text, i) => `
      <button class="search-suggest-item" type="button" role="option" data-suggest-idx="${i}" aria-selected="false">
        <span class="search-suggest-icon" aria-hidden="true"><svg width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round"><circle cx="11" cy="11" r="7"/><line x1="20" y1="20" x2="16.2" y2="16.2"/></svg></span>
        <span class="search-suggest-text">${highlightSuggestion(text, q)}</span>
        <svg class="search-suggest-arrow" width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><polyline points="9 18 15 12 9 6"/></svg>
      </button>
    `).join("");
    searchSuggestEl.classList.remove("hidden");
    positionSearchSuggest();
    searchInputEl.setAttribute("aria-expanded", "true");
  }

  function setActiveSuggestion(idx) {
    if (!suggestState.items.length) return;
    const n = suggestState.items.length;
    suggestState.activeIndex = ((idx % n) + n) % n;
    searchSuggestEl.querySelectorAll(".search-suggest-item").forEach((el, i) => {
      const active = i === suggestState.activeIndex;
      el.classList.toggle("is-active", active);
      el.setAttribute("aria-selected", active ? "true" : "false");
      if (active && el.scrollIntoView) el.scrollIntoView({ block: "nearest" });
    });
  }

  function scheduleSearchSuggestions(q, delay = 170) {
    clearTimeout(suggestState.timer);
    if (!q) {
      suggestState.pending = "";
      hideSearchSuggest();
      return;
    }
    suggestState.timer = setTimeout(() => {
      if (suggestState.busy) {
        suggestState.pending = q;
        return;
      }
      if (suggestState.lastSent === q && suggestState.query === q) return;
      suggestState.busy = true;
      suggestState.pending = "";
      suggestState.lastSent = q;
      send("searchSuggestions", { query: q });
    }, delay);
  }

  function runSearchQuery(q) {
    const clean = String(q || "").trim();
    if (!clean) return;
    clearTimeout(suggestState.timer);
    suggestState.timer = 0;
    suggestState.pending = "";
    suggestState.lastSent = "";
    hideSearchSuggest();
    if (/^(https?:\/\/)?(www\.|m\.|on\.)?soundcloud\.com\//i.test(clean)) {
      send("resolveUrl", { url: clean });
      return;
    }
    state.search.query = clean;
    state.search.loading = true;
    state.search.tracks = [];
    state.search.playlists = [];
    state.search.users = [];
    navigateTo("search");
    send("search", { query: clean, category: state.search.category });
  }

  function chooseSearchSuggestion(text) {
    if (!text) return;
    if (searchInputEl) searchInputEl.value = text;
    runSearchQuery(text);
  }

  searchSuggestEl.addEventListener("pointerdown", (e) => {
    const btn = e.target.closest(".search-suggest-item");
    if (!btn) return;
    e.preventDefault();
    chooseSearchSuggestion(suggestState.items[Number(btn.dataset.suggestIdx)]);
  });

  searchInputEl.addEventListener("input", () => {
    const q = searchInputEl.value.trim();
    if (q !== suggestState.query) hideSearchSuggest();
    scheduleSearchSuggestions(q);
  });

  searchInputEl.addEventListener("keydown", (e) => {
    const open = !searchSuggestEl.classList.contains("hidden") && suggestState.items.length > 0;
    if (e.key === "ArrowDown" && open) {
      e.preventDefault();
      setActiveSuggestion(suggestState.activeIndex + 1);
    } else if (e.key === "ArrowUp" && open) {
      e.preventDefault();
      setActiveSuggestion(suggestState.activeIndex < 0 ? suggestState.items.length - 1 : suggestState.activeIndex - 1);
    } else if (e.key === "Escape") {
      if (open) {
        e.preventDefault();
        hideSearchSuggest();
      }
    } else if (e.key === "Enter" && open && suggestState.activeIndex >= 0) {
      e.preventDefault();
      chooseSearchSuggestion(suggestState.items[suggestState.activeIndex]);
    }
  });

  searchInputEl.addEventListener("focus", () => {
    const q = searchInputEl.value.trim();
    if (!q) return;
    if (suggestState.query !== q || !suggestState.items.length) scheduleSearchSuggestions(q, 0);
    else positionSearchSuggest();
  });

  searchInputEl.addEventListener("blur", () => {
    hideSearchSuggest();
  });

  window.addEventListener("resize", positionSearchSuggest);
  window.addEventListener("scroll", positionSearchSuggest, true);
  if (window.visualViewport) {
    window.visualViewport.addEventListener("resize", positionSearchSuggest);
    window.visualViewport.addEventListener("scroll", positionSearchSuggest);
  }

  document.getElementById("searchForm").addEventListener("submit", (e) => {
    e.preventDefault();
    runSearchQuery(searchInputEl ? searchInputEl.value : "");
  });

  document.getElementById("btnRefresh").addEventListener("click", () => {
    if (state.view === "discover" || state.view === "mixes") {
      state.discover.loading = true;
      renderMain();
      send("loadDiscover", { force: true });
    } else if (state.view === "wave") {
      const prevIds = (state.wave.tracks || []).map((tr) => tr.id).filter(Boolean);
      state.wave.tracks = [];
      state.wave.loading = true;
      state.wave.error = "";
      state.tasteDirty = false;
      renderMain();
      send("loadWave", {
        append: false,
        forceRefresh: true,
        seedTrackId: state.nowPlaying ? state.nowPlaying.id : 0,
        excludeIds: prevIds,
      });
    } else if (state.view === "stream" && state.user) {
      state.stream.tracks = [];
      state.stream.playlists = [];
      state.stream.nextHref = "";
      state.stream.loading = true;
      state.stream.error = "";
      renderMain();
      send("loadStream", { forceRefresh: true });
    } else if (state.view === "likes" && state.user) {
      state.likes.loading = true;
      renderMain();
      send("loadLikes", {});
    } else if (state.view === "library" && state.user) {
      state.library.loading = true;
      renderMain();
      send("loadLibrary");
    } else if (state.view === "history") {
      state.history.loading = true;
      renderMain();
      send("loadHistory");
    } else if (state.view === "offline") {
      state.offline.loading = true;
      renderMain();
      send("loadOffline");
    } else if (state.view === "stats") {
      state.stats.loading = true;
      renderMain();
      send("loadStats");
    } else if (state.view === "playlist" && state.playlistDetail.data) {
      send("loadPlaylist", { id: state.playlistDetail.data.id || 0, urn: state.playlistDetail.data.urn || "" });
    } else if (state.view === "artist" && state.artistDetail.user) {
      send("loadArtist", { id: state.artistDetail.user.id });
    } else if (state.view === "now" && state.nowPlaying) {
      state.related = { trackId: state.nowPlaying.id, tracks: [], loading: true };
      state.comments = { trackId: state.nowPlaying.id, items: [], nextHref: "", loading: true, error: "" };
      renderMain();
      send("loadTrackExtras", { trackId: state.nowPlaying.id });
    } else if (state.view === "settings") {
      send("checkNetwork");
    }
  });

  document.getElementById("btnToggleQueue").addEventListener("click", () => {
    state.queueOpen = !state.queueOpen;
    document.getElementById("queueDrawer").classList.toggle("collapsed", !state.queueOpen);
    document.getElementById("btnToggleQueue").classList.toggle("active", state.queueOpen);
  });
  document.getElementById("btnCloseQueue").addEventListener("click", () => {
    state.queueOpen = false;
    document.getElementById("queueDrawer").classList.add("collapsed");
    document.getElementById("btnToggleQueue").classList.remove("active");
  });

  document.getElementById("queueContextBtn").addEventListener("click", openActiveContext);
  document.getElementById("playerContextBtn").addEventListener("click", openActiveContext);
  document.getElementById("btnClearQueue").addEventListener("click", () => send("clearQueue"));
  document.getElementById("btnPlayPause").addEventListener("click", () => send("togglePlayPause"));
  document.getElementById("btnNext").addEventListener("click", () => send("nextTrack"));
  document.getElementById("btnPrev").addEventListener("click", () => send("prevTrack"));
  document.getElementById("btnShuffle").addEventListener("click", () => send("toggleShuffle"));
  document.getElementById("btnRepeat").addEventListener("click", () => send("cycleRepeat"));

  document.getElementById("btnOpenNowPlaying").addEventListener("click", () => {
    if (MOBILE_OPT) openMobileNowSheet();
    else navigateTo("now");
  });
  document.getElementById("playerTitle").addEventListener("click", () => {
    if (state.nowPlaying) navigateTo("now");
  });

  document.getElementById("btnPlayerLike").addEventListener("click", () => {
    if (state.nowPlaying) {
      requestToggleLike(state.nowPlaying.id, !state.nowPlaying.liked);
    }
  });
  document.getElementById("btnPlayerDislike").addEventListener("click", () => {
    if (state.nowPlaying) {
      send("dislikeTrack", { trackId: state.nowPlaying.id, disliked: !state.dislikedTracks.has(state.nowPlaying.id) });
    }
  });
  document.getElementById("btnPlayerAddPlaylist").addEventListener("click", () => {
    if (state.nowPlaying) openPlaylistModal(state.nowPlaying);
  });
  document.getElementById("btnPlayerStation").addEventListener("click", () => {
    if (state.nowPlaying) {
      send("startStation", { trackId: state.nowPlaying.id });
    }
  });
  document.getElementById("btnPlayerCopyLink").addEventListener("click", () => {
    if (state.nowPlaying) {
      copyTrackLink(state.nowPlaying);
    }
  });
  document.getElementById("playerArtist").addEventListener("click", () => {
    if (state.nowPlaying && state.nowPlaying.artistId) {
      openArtist(state.nowPlaying.artistId);
    }
  });

  // Mobile full-screen Now Playing sheet bindings
  if (MOBILE_OPT) {
    const mnpSheet = document.getElementById("mobileNowSheet");
    if (mnpSheet) mnpSheet.hidden = false;
    const mnpCloseBtn = document.getElementById("mnpClose");
    if (mnpCloseBtn) mnpCloseBtn.addEventListener("click", closeMobileNowSheet);
    const mnpTitleBtn = document.getElementById("mnpTitle");
    if (mnpTitleBtn) {
      mnpTitleBtn.addEventListener("click", () => {
        closeMobileNowSheet();
        navigateTo("now");
      });
    }
    const mnpArtistBtn = document.getElementById("mnpArtist");
    if (mnpArtistBtn) {
      mnpArtistBtn.addEventListener("click", () => {
        const tr = state.nowPlaying;
        if (tr && Number(tr.artistId || 0) > 0) {
          closeMobileNowSheet();
          openArtist(tr.artistId);
        }
      });
    }
    const mnpPrevBtn = document.getElementById("mnpPrev");
    if (mnpPrevBtn) mnpPrevBtn.addEventListener("click", () => send("prevTrack"));
    const mnpPlayBtn = document.getElementById("mnpPlayPause");
    if (mnpPlayBtn) mnpPlayBtn.addEventListener("click", () => send("togglePlayPause"));
    const mnpNextBtn = document.getElementById("mnpNext");
    if (mnpNextBtn) mnpNextBtn.addEventListener("click", () => send("nextTrack"));
    const mnpShuffleBtn = document.getElementById("mnpShuffle");
    if (mnpShuffleBtn) mnpShuffleBtn.addEventListener("click", () => send("toggleShuffle"));
    const mnpRepeatBtn = document.getElementById("mnpRepeat");
    if (mnpRepeatBtn) mnpRepeatBtn.addEventListener("click", () => send("cycleRepeat"));
    const mnpLikeBtn = document.getElementById("mnpLike");
    if (mnpLikeBtn) {
      mnpLikeBtn.addEventListener("click", () => {
        if (state.nowPlaying) requestToggleLike(state.nowPlaying.id, !state.nowPlaying.liked);
      });
    }
    const mnpDspBtn = document.getElementById("mnpDsp");
    if (mnpDspBtn) {
      mnpDspBtn.addEventListener("click", (e) => {
        e.stopPropagation();
        const btn = document.getElementById("btnDsp");
        if (btn) btn.click();
      });
    }
    const mnpQueueBtn = document.getElementById("mnpQueue");
    if (mnpQueueBtn) {
      mnpQueueBtn.addEventListener("click", () => {
        closeMobileNowSheet();
        const qd = document.getElementById("queueDrawer");
        if (!qd || qd.classList.contains("collapsed")) {
          const btn = document.getElementById("btnToggleQueue");
          if (btn) btn.click();
        }
      });
    }
    const mnpSeek = document.getElementById("mnpSeek");
    if (mnpSeek) {
      mnpSeek.addEventListener("input", () => {
        if (!state.nowPlaying) return;
        state.mnpSeeking = true;
        const ratio = Math.max(0, Math.min(1, Number(mnpSeek.value) / 1000));
        paintMobileNowSeek(ratio);
        const dur = state.progress.durationSec || ((state.nowPlaying.durationMs || 0) / 1000);
        const e = document.getElementById("mnpElapsed");
        if (e) e.textContent = formatTime(ratio * dur);
      });
      const commitMnpSeek = () => {
        if (!state.mnpSeeking) return;
        state.mnpSeeking = false;
        const tr = state.nowPlaying;
        const dur = state.progress.durationSec || ((tr && tr.durationMs ? tr.durationMs : 0) / 1000);
        const ratio = Math.max(0, Math.min(1, Number(mnpSeek.value) / 1000));
        if (tr && dur > 0) {
          const target = ratio * dur;
          state.progress.positionSec = target;
          send("seek", { seconds: target });
          renderPlayerBar();
        } else {
          paintMobileNowSeek(ratio);
        }
      };
      mnpSeek.addEventListener("change", commitMnpSeek);
      mnpSeek.addEventListener("pointerup", commitMnpSeek);
      mnpSeek.addEventListener("pointercancel", () => {
        state.mnpSeeking = false;
        updateMobileNowSheet();
      });
    }
  }

  document.getElementById("btnMute").addEventListener("click", () => {
    state.settings.muted = !state.settings.muted;
    send("setMuted", { muted: state.settings.muted });
    updateVolumeUi();
  });

  document.getElementById("volumeSlider").addEventListener("input", (e) => {
    const vol = Number(e.target.value) / 100;
    state.settings.volume = vol;
    state.settings.muted = false;
    send("setMuted", { muted: false });
    send("setVolume", { volume: vol });
    updateVolumeUi();
  });

  // DSP Studio & 10-band EQ Popover events
  const dspPopover = document.getElementById("dspPopover");
  const eqRack = document.getElementById("dspEqRack");
  eqRack.innerHTML = EQ_BAND_LABELS.map((label, idx) => `
    <div class="eq-band" data-eq-band="${idx}">
      <span class="eq-band-val" data-eq-val="${idx}">0</span>
      <div class="eq-rail" data-eq-rail="${idx}" role="slider" tabindex="0" aria-valuemin="-12" aria-valuemax="12" aria-valuenow="0" aria-label="${label} Hz">
        <div class="eq-zero-line"></div>
        <div class="eq-fill" data-eq-fill="${idx}"></div>
        <div class="eq-thumb" data-eq-thumb="${idx}"></div>
      </div>
      <span class="eq-band-freq">${label}</span>
    </div>
  `).join("");

  let eqSendTimer = 0;
  function commitEqBands(immediate = false) {
    state.settings.eqPreset = "custom";
    updateDspUi();
    const flush = () => {
      eqSendTimer = 0;
      send("setAudioDsp", { eqPreset: "custom", eqBands: state.settings.eqBands });
    };
    if (immediate) {
      if (eqSendTimer) clearTimeout(eqSendTimer);
      flush();
    } else if (!eqSendTimer) {
      eqSendTimer = setTimeout(flush, 45);
    }
  }

  let activeEqBand = -1;
  function applyEqPointerY(bandIdx, clientY, immediate = false) {
    const rail = document.querySelector(`[data-eq-rail="${bandIdx}"]`);
    if (!rail) return;
    const rect = rail.getBoundingClientRect();
    if (!rect.height) return;
    const ratio = 1 - Math.max(0, Math.min(1, (clientY - rect.top) / rect.height));
    const db = Math.round((ratio * 24 - 12) * 2) / 2;
    const nextBands = Array.isArray(state.settings.eqBands) && state.settings.eqBands.length === 10
      ? [...state.settings.eqBands]
      : [...EQ_PRESET_CURVES.default];
    nextBands[bandIdx] = Math.max(-12, Math.min(12, db));
    state.settings.eqBands = nextBands;
    commitEqBands(immediate);
  }

  eqRack.querySelectorAll(".eq-rail").forEach((rail) => {
    const idx = Number(rail.dataset.eqRail);
    rail.addEventListener("mousedown", (e) => {
      if (e.button !== 0) return;
      e.preventDefault();
      activeEqBand = idx;
      applyEqPointerY(idx, e.clientY, false);
    });
    rail.addEventListener("dblclick", () => {
      const nextBands = Array.isArray(state.settings.eqBands) && state.settings.eqBands.length === 10
        ? [...state.settings.eqBands]
        : [...EQ_PRESET_CURVES.default];
      nextBands[idx] = 0;
      state.settings.eqBands = nextBands;
      commitEqBands(true);
    });
    rail.addEventListener("wheel", (e) => {
      e.preventDefault();
      const nextBands = Array.isArray(state.settings.eqBands) && state.settings.eqBands.length === 10
        ? [...state.settings.eqBands]
        : [...EQ_PRESET_CURVES.default];
      const delta = e.deltaY < 0 ? 1 : -1;
      nextBands[idx] = Math.max(-12, Math.min(12, (nextBands[idx] || 0) + delta));
      state.settings.eqBands = nextBands;
      commitEqBands(true);
    }, { passive: false });
    rail.addEventListener("keydown", (e) => {
      if (e.key !== "ArrowUp" && e.key !== "ArrowDown" && e.key !== "Home" && e.key !== "0") return;
      e.preventDefault();
      const nextBands = Array.isArray(state.settings.eqBands) && state.settings.eqBands.length === 10
        ? [...state.settings.eqBands]
        : [...EQ_PRESET_CURVES.default];
      if (e.key === "ArrowUp") nextBands[idx] = Math.min(12, (nextBands[idx] || 0) + 1);
      else if (e.key === "ArrowDown") nextBands[idx] = Math.max(-12, (nextBands[idx] || 0) - 1);
      else nextBands[idx] = 0;
      state.settings.eqBands = nextBands;
      commitEqBands(true);
    });
  });

  window.addEventListener("mousemove", (e) => {
    if (activeEqBand >= 0) {
      applyEqPointerY(activeEqBand, e.clientY, false);
    }
  });
  window.addEventListener("mouseup", () => {
    if (activeEqBand >= 0) {
      activeEqBand = -1;
      commitEqBands(true);
    }
  });

  document.getElementById("btnDsp").addEventListener("click", (e) => {
    e.stopPropagation();
    dspPopover.classList.toggle("hidden");
  });
  document.addEventListener("click", (e) => {
    if (!dspPopover.classList.contains("hidden") && !e.target.closest("#dspPopover") && !e.target.closest("#btnDsp")) {
      dspPopover.classList.add("hidden");
    }
  });
  document.getElementById("dspBoostSlider").addEventListener("input", (e) => {
    const pct = Number(e.target.value);
    state.settings.boostPercent = pct;
    updateDspUi();
    send("setAudioDsp", { boostPercent: pct });
  });
  document.getElementById("dspReverbSlider").addEventListener("input", (e) => {
    const rev = Number(e.target.value);
    state.settings.reverbPercent = rev;
    updateDspUi();
    send("setAudioDsp", { reverbPercent: rev });
  });
  document.getElementById("dspSpeedSlider").addEventListener("input", (e) => {
    const sp = Math.round(Number(e.target.value)) / 100;
    state.settings.playbackSpeed = sp;
    updateDspUi();
    send("setAudioDsp", { playbackSpeed: sp });
  });
  const pitchChkEl = document.getElementById("dspPitchLockChk");
  if (pitchChkEl) {
    pitchChkEl.addEventListener("change", (e) => {
      const keep = Boolean(e.target.checked);
      state.settings.preservePitch = keep;
      updateDspUi();
      send("setAudioDsp", { preservePitch: keep });
    });
  }
  document.getElementById("btnSpeedSlowed").addEventListener("click", () => {
    const nextRev = Math.max(state.settings.reverbPercent || 0, 38);
    state.settings.playbackSpeed = 0.85;
    state.settings.preservePitch = false;
    state.settings.reverbPercent = nextRev;
    updateDspUi();
    send("setAudioDsp", { playbackSpeed: 0.85, preservePitch: false, reverbPercent: nextRev });
  });
  document.getElementById("btnSpeedNormal").addEventListener("click", () => {
    state.settings.playbackSpeed = 1.0;
    state.settings.preservePitch = true;
    state.settings.reverbPercent = 0;
    updateDspUi();
    send("setAudioDsp", { playbackSpeed: 1.0, preservePitch: true, reverbPercent: 0 });
  });
  document.getElementById("btnSpeedNightcore").addEventListener("click", () => {
    state.settings.playbackSpeed = 1.18;
    state.settings.preservePitch = false;
    state.settings.reverbPercent = 0;
    updateDspUi();
    send("setAudioDsp", { playbackSpeed: 1.18, preservePitch: false, reverbPercent: 0 });
  });
  const btnSpeed125 = document.getElementById("btnSpeed125");
  if (btnSpeed125) {
    btnSpeed125.addEventListener("click", () => {
      state.settings.playbackSpeed = 1.25;
      state.settings.preservePitch = true;
      updateDspUi();
      send("setAudioDsp", { playbackSpeed: 1.25, preservePitch: true });
    });
  }
  const btnSpeed150 = document.getElementById("btnSpeed150");
  if (btnSpeed150) {
    btnSpeed150.addEventListener("click", () => {
      state.settings.playbackSpeed = 1.50;
      state.settings.preservePitch = true;
      updateDspUi();
      send("setAudioDsp", { playbackSpeed: 1.50, preservePitch: true });
    });
  }
  document.getElementById("dspCrossfadeSlider").addEventListener("input", (e) => {
    const cf = Number(e.target.value);
    state.settings.crossfadeSeconds = cf;
    updateDspUi();
    send("setAudioDsp", { crossfadeSeconds: cf });
  });
  document.getElementById("dspNormalizeChk").addEventListener("change", (e) => {
    const en = e.target.checked;
    state.settings.normalizeVolume = en;
    updateDspUi();
    send("setAudioDsp", { normalizeVolume: en });
  });
  document.querySelectorAll(".dsp-preset-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      const preset = btn.dataset.preset;
      state.settings.eqPreset = preset;
      if (EQ_PRESET_CURVES[preset]) {
        state.settings.eqBands = [...EQ_PRESET_CURVES[preset]];
      }
      updateDspUi();
      if (preset === "custom") {
        send("setAudioDsp", { eqPreset: "custom", eqBands: state.settings.eqBands });
      } else {
        send("setAudioDsp", { eqPreset: preset });
      }
    });
  });
  document.getElementById("btnResetDsp").addEventListener("click", () => {
    state.settings.boostPercent = 100;
    state.settings.eqPreset = "default";
    state.settings.eqBands = [...EQ_PRESET_CURVES.default];
    state.settings.playbackSpeed = 1.0;
    state.settings.preservePitch = true;
    state.settings.reverbPercent = 0;
    state.settings.normalizeVolume = false;
    state.settings.crossfadeSeconds = 0;
    updateDspUi();
    send("setAudioDsp", {
      boostPercent: 100,
      eqPreset: "default",
      playbackSpeed: 1.0,
      preservePitch: true,
      reverbPercent: 0,
      normalizeVolume: false,
      crossfadeSeconds: 0,
    });
  });

  // Token modal handlers
  document.getElementById("btnCloseTokenModal").addEventListener("click", closeTokenModal);
  document.getElementById("btnCancelTokenModal").addEventListener("click", closeTokenModal);
  document.getElementById("tokenModal").addEventListener("click", (e) => {
    if (e.target.id === "tokenModal") closeTokenModal();
  });
  document.getElementById("tokenForm").addEventListener("submit", (e) => {
    e.preventDefault();
    const token = document.getElementById("tokenInput").value.trim();
    if (!token) return;
    closeTokenModal();
    send("signInWithToken", { token });
  });

  // Interactive Waveform Scrubber
  const waveWrap = document.getElementById("waveformWrap");
  const hoverBadge = document.getElementById("waveformHoverTime");

  function getWaveRatioForWrap(wrap, clientX) {
    if (!wrap) return 0;
    const rect = wrap.getBoundingClientRect();
    return rect.width > 0 ? Math.min(1, Math.max(0, (clientX - rect.left) / rect.width)) : 0;
  }

  function seekToRatio(ratio) {
    const dur = state.progress.durationSec || (state.nowPlaying ? (state.nowPlaying.durationMs || 0) / 1000 : 0);
    if (dur > 0) {
      const target = ratio * dur;
      state.progress.positionSec = target;
      renderPlayerBar();
      send("seek", { seconds: target });
    }
  }

  waveWrap.addEventListener("mousemove", (e) => {
    const r = getWaveRatioForWrap(waveWrap, e.clientX);
    state.hoverRatio = r;
    const dur = state.progress.durationSec || (state.nowPlaying ? (state.nowPlaying.durationMs || 0) / 1000 : 0);
    if (dur > 0) {
      hoverBadge.textContent = formatTime(r * dur);
      hoverBadge.style.left = `${r * 100}%`;
      hoverBadge.classList.remove("hidden");
    }
    if (state.draggingWaveform) {
      seekToRatio(r);
    } else {
      drawWaveform();
    }
  });

  waveWrap.addEventListener("mouseleave", () => {
    state.hoverRatio = null;
    hoverBadge.classList.add("hidden");
    drawWaveform();
  });

  waveWrap.addEventListener("mousedown", (e) => {
    if (e.button !== 0) return;
    state.draggingWaveform = true;
    seekToRatio(getWaveRatioForWrap(waveWrap, e.clientX));
  });

  window.addEventListener("mouseup", () => {
    state.draggingWaveform = false;
    state.draggingMiniWaveform = false;
  });

  window.addEventListener("resize", () => {
    drawWaveform();
    drawMiniWaveform();
    drawSpectrum();
  });

  // Playlist picker & creator modal handlers
  document.getElementById("btnClosePlaylistModal").addEventListener("click", closePlaylistModal);
  document.getElementById("playlistModal").addEventListener("click", (e) => {
    if (e.target.id === "playlistModal") closePlaylistModal();
  });
  document.getElementById("createPlaylistForm").addEventListener("submit", (e) => {
    e.preventDefault();
    const title = document.getElementById("newPlaylistTitle").value.trim();
    if (!title) return;
    const isPublic = document.getElementById("newPlaylistPublic").checked;
    const trackId = state.playlistModalTrack ? state.playlistModalTrack.id : 0;
    closePlaylistModal();
    send("createPlaylist", { title, isPublic, trackId });
  });

  // Global in-app keyboard shortcuts
  window.addEventListener("keydown", (e) => {
    if (state.recordingHotkeyKey) {
      e.preventDefault();
      e.stopPropagation();
      if (e.key === "Escape") {
        state.recordingHotkeyKey = "";
        if (state.view === "settings") renderMain();
        return;
      }
      const spec = formatCapturedHotkey(e);
      if (spec) {
        const key = state.recordingHotkeyKey;
        state.recordingHotkeyKey = "";
        state.settings[key] = spec;
        send("updateSettings", { [key]: spec });
        if (state.view === "settings") renderMain();
      }
      return;
    }

    const tag = document.activeElement ? document.activeElement.tagName : "";
    const inInput = tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT";

    if (e.key === "Escape") {
      closeTokenModal();
      closePlaylistModal();
      dspPopover.classList.add("hidden");
    }
    if (e.altKey && e.key === "ArrowLeft") {
      e.preventDefault();
      goBack();
      return;
    }
    if (e.altKey && e.key === "ArrowRight") {
      e.preventDefault();
      goForward();
      return;
    }
    if ((e.ctrlKey || e.metaKey) && (e.key.toLowerCase() === "f" || e.key.toLowerCase() === "k")) {
      e.preventDefault();
      document.getElementById("searchInput").focus();
      document.getElementById("searchInput").select();
      return;
    }
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "l") {
      if (state.nowPlaying) {
        e.preventDefault();
        requestToggleLike(state.nowPlaying.id, !trackIdLikedState(state.nowPlaying.id));
      }
      return;
    }
    if (inInput) return;

    if (state.view === "dj" && state.djMixEnabled) {
      const k = e.key.toLowerCase();
      if (k === "q" && state.dj.decks[0].loaded) {
        e.preventDefault();
        send("djDeckTransport", { deck: 0, cmd: "toggle" });
        return;
      }
      if (k === "p" && state.dj.decks[1].loaded) {
        e.preventDefault();
        send("djDeckTransport", { deck: 1, cmd: "toggle" });
        return;
      }
      if (e.code === "Space" && (state.dj.decks[0].loaded || state.dj.decks[1].loaded)) {
        e.preventDefault();
        const targetDeck = state.dj.decks[0].loaded ? 0 : 1;
        send("djDeckTransport", { deck: targetDeck, cmd: "toggle" });
        return;
      }
    }

    if (e.code === "Space") {
      e.preventDefault();
      send("togglePlayPause");
    } else if (e.key.toLowerCase() === "m") {
      state.settings.muted = !state.settings.muted;
      send("setMuted", { muted: state.settings.muted });
      updateVolumeUi();
    } else if (e.key.toLowerCase() === "k" || e.key === "ArrowRight") {
      const dur = state.progress.durationSec || 0;
      if (dur > 0) send("seek", { seconds: Math.min(dur, (state.progress.positionSec || 0) + 5) });
    } else if (e.key.toLowerCase() === "j" || e.key === "ArrowLeft") {
      send("seek", { seconds: Math.max(0, (state.progress.positionSec || 0) - 5) });
    }
  });

  const btnNavBackEl = document.getElementById("btnNavBack");
  if (btnNavBackEl) btnNavBackEl.addEventListener("click", goBack);
  const btnNavForwardEl = document.getElementById("btnNavForward");
  if (btnNavForwardEl) btnNavForwardEl.addEventListener("click", goForward);

  initCosmicBackdrop();
  applyStaticI18n();
  updateHistoryNavButtons();
  updateDspUi();
  updateWindowControlsUi();
  renderPlayerBar();
  send("init");
})();
