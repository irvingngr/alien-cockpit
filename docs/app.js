(() => {
  'use strict';

  const SCREENS = [
    {
      id: 'keyboard',
      src: 'assets/screenshots/lighting-keyboard.png',
      tab: { en: 'Keyboard RGB', es: 'Teclado RGB' },
      title: {
        en: 'RGB Lighting Studio — Per-Key Keyboard',
        es: 'Estudio RGB — Teclado Tecla por Tecla'
      },
      desc: {
        en: 'Click or drag-select individual keys, quick-select WASD, F-keys, arrows, or numpad, apply 30fps effects including Aurora and keystroke Waves ripple, or probe physical LED IDs live.',
        es: 'Selecciona teclas individuales o por arrastre, usa grupos rápidos (WASD, F-Keys, flechas, numpad), aplica efectos fluidos a 30fps como Aurora y ondas al teclear, o prueba LEDs en vivo.'
      }
    },
    {
      id: 'mouse',
      src: 'assets/screenshots/lighting-mouse.png',
      tab: { en: 'Gaming Mouse', es: 'Mouse Gaming' },
      title: {
        en: 'RGB Lighting Studio — Wireless Gaming Mouse',
        es: 'Estudio RGB — Mouse Gaming Inalámbrico'
      },
      desc: {
        en: 'Target side strips, scroll wheel, and mouse emblem independently with dedicated per-zone brightness, static or morph animations, and instant hardware mapping.',
        es: 'Controla las franjas laterales, la rueda y el emblema del mouse de forma independiente con brillo por zona, efectos estáticos o morph y mapeo directo de hardware.'
      }
    },
    {
      id: 'chassis',
      src: 'assets/screenshots/lighting-chassis.png',
      tab: { en: 'Chassis & Touchpad', es: 'Chasis y Touchpad' },
      title: {
        en: 'RGB Lighting Studio — 45-LED Chassis & Touchpad',
        es: 'Estudio RGB — Chasis de 45 LEDs y Touchpad'
      },
      desc: {
        en: 'Fine-tune rear lightbar segments, left and right fan rings, power indicator, lid emblem, and 10-LED RGB touchpad zones with Aurora palettes and smooth transitions.',
        es: 'Ajusta con precisión la barra trasera, anillos de ventiladores, botón de encendido, emblema de tapa y las 10 zonas del touchpad RGB con paletas Aurora y transiciones suaves.'
      }
    },
    {
      id: 'performance',
      src: 'assets/screenshots/performance.png',
      tab: { en: 'Performance', es: 'Rendimiento' },
      title: {
        en: 'Performance & System Telemetry',
        es: 'Rendimiento y Telemetría del Sistema'
      },
      desc: {
        en: 'Monitor real-time CPU clocks and wattage, GPU utilization and temperature, DDR5 memory & XMP profiles, NVMe storage activity, and switch hardware BIOS thermal modes in one click.',
        es: 'Supervisa en tiempo real frecuencias y consumo de CPU, uso y temperatura de GPU, memoria DDR5 y perfil XMP, actividad de disco NVMe y cambia modos térmicos BIOS con un clic.'
      }
    },
    {
      id: 'thermals',
      src: 'assets/screenshots/thermals.png',
      tab: { en: 'Thermals & Fans', es: 'Térmicos y Fans' },
      title: {
        en: 'Thermals & Cooling Fan Telemetry',
        es: 'Sensores Térmicos y Ventiladores'
      },
      desc: {
        en: 'Read 12+ ESIF thermal sensors and live RPM telemetry across all cooling fans, with instant thermal presets and interactive custom BIOS fan curves.',
        es: 'Lee más de 12 sensores térmicos ESIF y telemetría RPM en vivo de todos los ventiladores, con perfiles térmicos instantáneos y curvas de ventilación BIOS personalizadas.'
      }
    },
    {
      id: 'battery',
      src: 'assets/screenshots/battery.png',
      tab: { en: 'Power & Battery', es: 'Energía y Batería' },
      title: {
        en: 'Power & Connected Devices Battery',
        es: 'Batería del Sistema y Dispositivos Conectados'
      },
      desc: {
        en: 'Real-time battery percentages for your laptop and wireless peripherals (controllers, headsets, mice) — mirrored directly in the Windows System Tray on hover and right-click.',
        es: 'Porcentaje de batería en tiempo real de tu portátil y periféricos inalámbricos (controles, audífonos, mouse), reflejado también en el System Tray al pasar el cursor y con clic derecho.'
      }
    },
    {
      id: 'profiles',
      src: 'assets/screenshots/profiles.png',
      tab: { en: 'Profiles', es: 'Perfiles' },
      title: {
        en: 'Command Profiles & 1-Click Theme Presets',
        es: 'Perfiles de Comando y Presets en 1 Clic'
      },
      desc: {
        en: 'Organize custom lighting and thermal profiles, duplicate or rename configurations, preview 1-click themes like Cyberpunk and Aurora Borealis, and auto-switch per app or game.',
        es: 'Organiza perfiles personalizados de iluminación y ventilación, duplica o renombra configuraciones, prueba temas en 1 clic como Cyberpunk o Aurora Borealis y cambia automáticamente por juego.'
      }
    },
    {
      id: 'system',
      src: 'assets/screenshots/system-boot.png',
      tab: { en: 'System', es: 'Sistema' },
      title: {
        en: 'System — Windows 11 Integration & Automation',
        es: 'Sistema — Integración con Windows 11 y Automatización'
      },
      desc: {
        en: 'Launch minimized to tray on Windows startup, auto-elevate for BIOS fan control, force-remap the Copilot (CP) key to any executable, customize startup animations, and configure battery rules.',
        es: 'Inicia minimizado en el tray con Windows, eleva permisos para control BIOS, remapea la tecla Copilot (CP) a cualquier ejecutable, personaliza animaciones de arranque y configura reglas de energía.'
      }
    },
    {
      id: 'about',
      src: 'assets/screenshots/about.png',
      tab: { en: 'About', es: 'Acerca de' },
      title: {
        en: 'About — 1-Click Auto-Updater, Credits & Companion Tools',
        es: 'Acerca de — Actualizador en 1 Clic, Créditos y Herramientas'
      },
      desc: {
        en: 'Check and install new GitHub releases in one click with automatic relaunch, access the official website, source repo, Ko-fi support, and explore companion open-source project Gamer CP.',
        es: 'Busca e instala nuevas versiones desde GitHub en un clic con reinicio automático, accede a la web oficial, repositorio, apoyo en Ko-fi y conoce el proyecto hermano de código abierto Gamer CP.'
      }
    }
  ];

  const I18N = {
    en: {
      navInterface: 'Interface',
      navCapabilities: 'Capabilities',
      navArchitecture: 'Architecture',
      navDownload: 'Install',
      headerDownload: 'Download',
      heroKicker: 'Windows 11 Native C++20 • Open Source MIT',
      heroTitle: 'Precision hardware control. Zero background bloat.',
      heroSubtitle: 'Alien Cockpit is an ultra-lightweight desktop command center for Windows 11. Manage per-key RGB lighting, ACPI thermal modes and fan curves, connected wireless battery telemetry, and automation profiles from a single standalone executable.',
      heroDownloadBtn: 'Download for Windows 11',
      heroGithubBtn: 'View Source Code',
      heroKofiBtn: 'Support on Ko-fi',
      spec1Val: '1 Standalone .EXE',
      spec1Label: 'All assets compiled inside',
      spec2Val: '~0% Idle CPU',
      spec2Label: 'Native C++20 engine',
      spec3Val: 'Dark Glass Tray HUD',
      spec3Label: 'Live telemetry & battery bars',
      spec4Val: '1-Click Updater',
      spec4Label: 'Direct from GitHub Releases',
      interfaceKicker: 'Complete Application Tour',
      interfaceTitle: 'Every module crafted for speed and clarity.',
      interfaceDesc: 'Inspect all nine real-time screens from Alien Cockpit. Switch views below or click any screenshot to inspect it in full lossless resolution.',
      expandLabel: 'Full Screen',
      capKicker: 'Core Engineering',
      capTitle: 'Built like an instrument, not an ad platform.',
      capDesc: 'Direct low-level USB HID and ACPI BIOS communication paired with a hardware-accelerated PerMonitorV2 WebView2 interface.',
      feat1Title: '30 FPS Per-Key & Zone RGB Studio',
      feat1Desc: 'Drag-select individual keys, rear lightbars, fan rings, wireless mouse zones, and multi-LED touchpads. Includes Static, Breathing, Pulse, Morph, Spectrum, Wave, Aurora palettes, keystroke Waves ripple, and a live Hardware LED Probe Deck.',
      feat2Title: 'ACPI BIOS Thermal & Fan Curves',
      feat2Desc: 'Monitor 12+ live ESIF thermal sensors alongside real-time multi-fan RPM gauges. Switch instantly between Battery, Quiet, Balanced, Performance, Overdrive, or custom drag-and-drop fan curves.',
      feat3Title: 'Real-Time System Telemetry',
      feat3Desc: 'Live gauges for CPU utilization, clock speed, package wattage, discrete GPU load and temperature, DDR5 memory allocation & XMP status, plus NVMe storage read/write throughput.',
      feat4Title: 'Unified Peripheral Battery Monitor',
      feat4Desc: 'Track your laptop battery alongside Xbox, DualSense Edge, Bluetooth & generic PS4 controllers, gaming headsets, and wireless mice — visible in-app and in the Dark Glass System Tray HUD.',
      feat5Title: 'Smart Profiles & Copilot Key Remap',
      feat5Desc: 'Auto-switch lighting and thermal profiles per app or power state, force-remap the hardware Copilot (CP) key to launch any .exe, and configure battery dimming, low-battery matrix alerts, and startup intros.',
      feat6Title: 'Single-File Portable & 1-Click Updates',
      feat6Desc: 'Every UI asset, stylesheet, icon, and hardware mapping table is compiled directly into one portable .exe with built-in 1-click GitHub auto-updating and zero loose folders.',
      trayKicker: 'Always One Glance Away',
      trayTitle: 'Dark Glass System Tray HUD & Live Battery Gauges',
      trayDesc: 'Keep Alien Cockpit tucked quietly in the notification area. Check live CPU, GPU, RAM, temperature, and exact battery bars for every connected device without even opening the main window.',
      trayPoint1: 'Floating Dark Glass Hover HUD displays lighting status, live telemetry, and color-coded battery bars for every device',
      trayPoint2: 'Custom right-click menu with vector device icons, Quick Jump flyouts, Thermal Mode, Lighting Profiles, and 1-click updates',
      trayPoint3: 'Supports laptop battery plus Xbox, DualSense Edge, PS4 Bluetooth/generic controllers, headsets, and wireless mice',
      archKicker: 'Lightweight Architecture',
      archTitle: 'Engineered to stay out of your way.',
      archDesc: 'Heavy preinstalled hardware control suites run permanent background daemons, telemetry collectors, and auto-updaters. Alien Cockpit strips everything down to one clean native binary.',
      colMetric: 'Dimension',
      colHeavy: 'Heavy Vendor Suites',
      colCockpit: 'Alien Cockpit',
      row1Name: 'Idle CPU Overhead',
      row1Old: '2%–8% constant polling & telemetry',
      row1New: 'Near 0% idle native C++20 loop',
      row2Name: 'Package & Disk Footprint',
      row2Old: '500 MB+ multi-service installer',
      row2New: '1 standalone portable .exe, zero loose folders',
      row3Name: 'Background Services',
      row3Old: 'Multiple always-on Windows services & updaters',
      row3New: 'Zero background services — closes cleanly on exit',
      row4Name: 'Peripheral Battery Status',
      row4Old: 'Split across separate brand apps',
      row4New: 'Unified UI + Dark Glass System Tray HUD & battery bars',
      row5Name: 'Privacy & Licensing',
      row5Old: 'Proprietary, telemetry-heavy, account prompts',
      row5New: '100% offline, open-source MIT License',
      dlKicker: 'Quick Installation',
      dlTitle: 'Ready to run in seconds.',
      dlDesc: 'No installer wizard, no loose resource folders, and no Visual Studio required. Download the standalone executable and launch.',
      step1Title: 'Download the latest release',
      step1Desc: 'Grab the precompiled standalone Windows x64 executable or ZIP archive directly from GitHub Releases.',
      step2Title: 'Run directly anywhere',
      step2Desc: 'Place the single .exe in any folder and launch it. All interface assets and device mappings are compiled inside.',
      step3Title: 'Optional BIOS fan elevation',
      step3Desc: 'Enable “Always Run as Administrator” in System for automatic elevated ACPI BIOS fan curve control.',
      bottomDownloadBtn: 'Download Latest Release',
      bottomKofiBtn: 'Support on Ko-fi',
      allReleasesBtn: 'All Releases',
      footerReleases: 'Releases',
      footerKofi: 'Support on Ko-fi',
      footerDisclaimer: 'Alien Cockpit is independent open-source software crafted by Irving Ngr and released under the MIT License. Not affiliated with, endorsed by, or sponsored by any PC or peripheral hardware manufacturer. Provided “as is” without warranty of any kind.'
    },
    es: {
      navInterface: 'Interfaz',
      navCapabilities: 'Funciones',
      navArchitecture: 'Arquitectura',
      navDownload: 'Instalar',
      headerDownload: 'Descargar',
      heroKicker: 'Windows 11 C++20 Nativo • Código Abierto MIT',
      heroTitle: 'Control de hardware de precisión. Cero bloatware en segundo plano.',
      heroSubtitle: 'Alien Cockpit es un centro de comando ultraligero para Windows 11. Controla iluminación RGB tecla por tecla, modos térmicos ACPI y curvas de ventiladores, batería de dispositivos inalámbricos en el tray y perfiles desde un solo ejecutable portátil.',
      heroDownloadBtn: 'Descargar para Windows 11',
      heroGithubBtn: 'Ver Código Fuente',
      heroKofiBtn: 'Apoyar en Ko-fi',
      spec1Val: '1 Solo .EXE',
      spec1Label: 'Todos los archivos compilados',
      spec2Val: '~0% CPU Inactivo',
      spec2Label: 'Motor nativo en C++20',
      spec3Val: 'Tray HUD Dark Glass',
      spec3Label: 'Telemetría y barras de batería',
      spec4Val: 'Updater en 1 Clic',
      spec4Label: 'Directo desde GitHub Releases',
      interfaceKicker: 'Recorrido Completo',
      interfaceTitle: 'Cada módulo diseñado para velocidad y claridad.',
      interfaceDesc: 'Explora las nueve pantallas reales de Alien Cockpit en alta resolución. Cambia de vista abajo o haz clic en cualquier captura para verla a pantalla completa.',
      expandLabel: 'Pantalla Completa',
      capKicker: 'Ingeniería Principal',
      capTitle: 'Construido como un instrumento, no como software pesado.',
      capDesc: 'Comunicación directa de bajo nivel por USB HID y ACPI BIOS junto a una interfaz WebView2 nítida con soporte PerMonitorV2.',
      feat1Title: 'Estudio RGB a 30 FPS por Tecla y Zona',
      feat1Desc: 'Selecciona teclas individuales, barra trasera, anillos de ventiladores, zonas del mouse y touchpad RGB. Incluye Estático, Respiración, Pulso, Morph, Espectro, Onda, paletas Aurora, efecto Waves al teclear y probador de LEDs en vivo.',
      feat2Title: 'Control Térmico y Curvas de Ventilación BIOS',
      feat2Desc: 'Monitorea más de 12 sensores ESIF junto con medidores RPM en tiempo real. Alterna al instante entre Batería, Silencioso, Balanceado, Rendimiento, Overdrive o curvas personalizadas.',
      feat3Title: 'Telemetría del Sistema en Tiempo Real',
      feat3Desc: 'Indicadores en vivo de uso, frecuencia y consumo de CPU, carga y temperatura de GPU dedicada, memoria DDR5 y perfil XMP, además de velocidades de lectura y escritura NVMe.',
      feat4Title: 'Monitor Unificado de Baterías Inalámbricas',
      feat4Desc: 'Consulta la batería del portátil junto a controles Xbox, DualSense Edge, PS4 Bluetooth/genéricos, audífonos y mouses inalámbricos — tanto en la app como en el HUD Dark Glass del System Tray.',
      feat5Title: 'Perfiles Inteligentes y Remapeo Tecla Copilot',
      feat5Desc: 'Cambia perfiles automáticamente según app o energía, remapea la tecla física Copilot (CP) para lanzar cualquier .exe y configura atenuación en batería, alertas en teclado y animaciones de arranque.',
      feat6Title: 'Ejecutable Portátil y Actualizador en 1 Clic',
      feat6Desc: 'Todos los archivos de interfaz, estilos, íconos y tablas de hardware están compilados dentro de un solo .exe con actualizador automático en 1 clic desde GitHub y cero archivos sueltos.',
      trayKicker: 'Siempre a Un Vistazo',
      trayTitle: 'HUD Dark Glass en el System Tray con Barras de Batería',
      trayDesc: 'Mantén Alien Cockpit discreto en el área de notificaciones. Consulta CPU, GPU, RAM, temperatura y barras exactas de batería de cada dispositivo conectado sin abrir la ventana principal.',
      trayPoint1: 'Tarjeta flotante Dark Glass al pasar el cursor con estado de luces, telemetría en vivo y barras de batería codificadas por color',
      trayPoint2: 'Menú de clic derecho personalizado con íconos vectoriales, accesos Quick Jump, Modo Térmico, Perfiles y actualizaciones en 1 clic',
      trayPoint3: 'Compatible con batería de portátil y controles Xbox, DualSense Edge, PS4 Bluetooth/genéricos, audífonos y mouses inalámbricos',
      archKicker: 'Arquitectura Ligera',
      archTitle: 'Diseñado para no estorbar tu sistema.',
      archDesc: 'Las suites preinstaladas consumen recursos con servicios permanentes, telemetría y actualizadores en segundo plano. Alien Cockpit reduce todo a un único binario nativo.',
      colMetric: 'Aspecto',
      colHeavy: 'Suites Pesadas Tradicionales',
      colCockpit: 'Alien Cockpit',
      row1Name: 'Consumo de CPU en reposo',
      row1Old: '2%–8% de sondeo constante y telemetría',
      row1New: 'Cerca de 0% en reposo con núcleo C++20 nativo',
      row2Name: 'Tamaño e instalación',
      row2Old: 'Instaladores de 500 MB+ con múltiples carpetas',
      row2New: '1 solo .exe portátil, cero archivos sueltos',
      row3Name: 'Servicios en segundo plano',
      row3Old: 'Múltiples servicios de Windows y actualizadores activos',
      row3New: 'Cero servicios permanentes — se cierra limpiamente',
      row4Name: 'Batería de periféricos',
      row4Old: 'Repartida en apps separadas de cada marca',
      row4New: 'Panel unificado + HUD Dark Glass en el System Tray con barras',
      row5Name: 'Privacidad y licencia',
      row5Old: 'Propietario, con telemetría y avisos de cuenta',
      row5New: '100% offline, código abierto bajo Licencia MIT',
      dlKicker: 'Instalación Rápida',
      dlTitle: 'Listo para usar en segundos.',
      dlDesc: 'Sin asistentes de instalación, sin carpetas sueltas y sin necesidad de compilar nada. Descarga el ejecutable único y ábrelo.',
      step1Title: 'Descarga la última versión',
      step1Desc: 'Obtén el ejecutable precompilado para Windows 64-bit o el archivo ZIP directamente desde GitHub Releases.',
      step2Title: 'Ejecútalo en cualquier carpeta',
      step2Desc: 'Guarda el único archivo .exe donde prefieras y ábrelo. Toda la interfaz y mapeos están integrados adentro.',
      step3Title: 'Control opcional de ventiladores BIOS',
      step3Desc: 'Activa “Always Run as Administrator” en System para controlar curvas ACPI BIOS automáticamente.',
      bottomDownloadBtn: 'Descargar Última Versión',
      bottomKofiBtn: 'Apoyar en Ko-fi',
      allReleasesBtn: 'Todas las Versiones',
      footerReleases: 'Versiones',
      footerKofi: 'Apoyar en Ko-fi',
      footerDisclaimer: 'Alien Cockpit es software independiente de código abierto creado por Irving Ngr bajo Licencia MIT. No está afiliado, respaldado ni patrocinado por ningún fabricante de PC o periféricos. Se proporciona “tal cual”, sin garantía de ningún tipo.'
    }
  };

  let currentLang = 'en';
  let currentIndex = 0;

  const tabsEl = document.getElementById('showcase-tabs');
  const filmstripEl = document.getElementById('showcase-filmstrip');
  const mainImgEl = document.getElementById('showcase-main-img');
  const titleEl = document.getElementById('showcase-title');
  const descEl = document.getElementById('showcase-desc');
  const counterEl = document.getElementById('showcase-counter');
  const prevBtn = document.getElementById('stage-prev');
  const nextBtn = document.getElementById('stage-next');
  const zoomBtn = document.getElementById('stage-zoom-btn');
  const heroPreviewImg = document.getElementById('hero-preview-img');

  const lightbox = document.getElementById('lightbox');
  const lightboxImg = document.getElementById('lightbox-img');
  const lightboxCaption = document.getElementById('lightbox-caption');
  const lightboxCounter = document.getElementById('lightbox-counter');
  const lightboxClose = document.getElementById('lightbox-close');

  function formatIndex(idx) {
    return `${String(idx + 1).padStart(2, '0')} / ${String(SCREENS.length).padStart(2, '0')}`;
  }

  function renderTabsAndThumbs() {
    tabsEl.innerHTML = '';
    filmstripEl.innerHTML = '';

    SCREENS.forEach((screen, idx) => {
      const tab = document.createElement('button');
      tab.type = 'button';
      tab.className = `showcase-tab${idx === currentIndex ? ' active' : ''}`;
      tab.id = `tab-screen-${screen.id}`;
      tab.setAttribute('role', 'tab');
      tab.setAttribute('aria-selected', idx === currentIndex ? 'true' : 'false');
      tab.textContent = screen.tab[currentLang];
      tab.addEventListener('click', () => selectScreen(idx));
      tabsEl.appendChild(tab);

      const thumb = document.createElement('button');
      thumb.type = 'button';
      thumb.className = `thumb-btn${idx === currentIndex ? ' active' : ''}`;
      thumb.setAttribute('aria-label', screen.title[currentLang]);
      const img = document.createElement('img');
      img.src = screen.src;
      img.alt = screen.title[currentLang];
      img.loading = 'lazy';
      thumb.appendChild(img);
      thumb.addEventListener('click', () => selectScreen(idx));
      filmstripEl.appendChild(thumb);
    });
  }

  function updateStage(animate) {
    const screen = SCREENS[currentIndex];
    if (animate) {
      mainImgEl.classList.add('is-fading');
      window.setTimeout(() => {
        mainImgEl.src = screen.src;
        mainImgEl.alt = screen.title[currentLang];
        mainImgEl.classList.remove('is-fading');
      }, 110);
    } else {
      mainImgEl.src = screen.src;
      mainImgEl.alt = screen.title[currentLang];
    }

    titleEl.textContent = screen.title[currentLang];
    descEl.textContent = screen.desc[currentLang];
    counterEl.textContent = formatIndex(currentIndex);

    Array.from(tabsEl.children).forEach((el, idx) => {
      const active = idx === currentIndex;
      el.classList.toggle('active', active);
      el.setAttribute('aria-selected', active ? 'true' : 'false');
    });

    Array.from(filmstripEl.children).forEach((el, idx) => {
      el.classList.toggle('active', idx === currentIndex);
    });

    if (lightbox.classList.contains('open')) {
      syncLightbox();
    }
  }

  function selectScreen(idx) {
    currentIndex = (idx + SCREENS.length) % SCREENS.length;
    updateStage(true);
  }

  function syncLightbox() {
    const screen = SCREENS[currentIndex];
    lightboxImg.src = screen.src;
    lightboxImg.alt = screen.title[currentLang];
    lightboxCaption.textContent = screen.title[currentLang];
    lightboxCounter.textContent = formatIndex(currentIndex);
  }

  function openLightbox(idx) {
    if (typeof idx === 'number') {
      currentIndex = idx;
      updateStage(false);
    }
    syncLightbox();
    lightbox.classList.add('open');
    document.body.style.overflow = 'hidden';
  }

  function closeLightbox() {
    lightbox.classList.remove('open');
    document.body.style.overflow = '';
  }

  function applyLanguage(lang) {
    currentLang = lang === 'es' ? 'es' : 'en';
    document.documentElement.lang = currentLang;
    try {
      localStorage.setItem('cockpit_web_lang', currentLang);
    } catch (_) {}

    const dict = I18N[currentLang];
    document.querySelectorAll('[data-i18n]').forEach((el) => {
      const key = el.getAttribute('data-i18n');
      if (dict[key]) {
        el.textContent = dict[key];
      }
    });

    document.querySelectorAll('.lang-btn').forEach((btn) => {
      btn.classList.toggle('active', btn.dataset.lang === currentLang);
    });

    renderTabsAndThumbs();
    updateStage(false);
  }

  // Event listeners
  prevBtn.addEventListener('click', () => selectScreen(currentIndex - 1));
  nextBtn.addEventListener('click', () => selectScreen(currentIndex + 1));
  zoomBtn.addEventListener('click', () => openLightbox());
  mainImgEl.addEventListener('click', () => openLightbox());
  if (heroPreviewImg) {
    heroPreviewImg.addEventListener('click', () => openLightbox(3));
  }
  lightboxClose.addEventListener('click', closeLightbox);
  lightbox.addEventListener('click', (e) => {
    if (e.target === lightbox) closeLightbox();
  });

  document.addEventListener('keydown', (e) => {
    if (!lightbox.classList.contains('open')) return;
    if (e.key === 'Escape') closeLightbox();
    if (e.key === 'ArrowRight') selectScreen(currentIndex + 1);
    if (e.key === 'ArrowLeft') selectScreen(currentIndex - 1);
  });

  document.querySelectorAll('.lang-btn').forEach((btn) => {
    btn.addEventListener('click', () => applyLanguage(btn.dataset.lang));
  });

  // Fetch latest GitHub release tag (graceful fallback to static badge)
  fetch('https://api.github.com/repos/irvingngr/alien-cockpit/releases/latest', {
    headers: { Accept: 'application/vnd.github+json' }
  })
    .then((res) => (res.ok ? res.json() : null))
    .then((data) => {
      if (data && data.tag_name) {
        const badge = document.getElementById('latest-version-badge');
        if (badge) badge.textContent = data.tag_name;
      }
    })
    .catch(() => {});

  // Detect saved or browser language
  let initialLang = 'en';
  try {
    const saved = localStorage.getItem('cockpit_web_lang');
    if (saved === 'es' || saved === 'en') {
      initialLang = saved;
    } else if ((navigator.language || '').toLowerCase().startsWith('es')) {
      initialLang = 'es';
    }
  } catch (_) {}

  applyLanguage(initialLang);
})();
