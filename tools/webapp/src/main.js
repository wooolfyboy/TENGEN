import './fonts.css';
import './hud.css';

import { T } from './core/util.js';
import ASTRO_DATA from './data/astro_data.js';
T.DATA = ASTRO_DATA;

import './core/i18n.js';
import './core/theme.js';
import './core/canvas.js';
import './core/gl.js';
import './core/store.js';
import './core/stream.js';
import './core/gps.js';

import './views/hq.js';
import './views/hq_holo.js';
import './views/hq_loc.js';
import './views/hq_bb.js';
import './views/ble.js';
import './views/wifi.js';
import './views/wifi_diag_charts.js';
import './views/wifi_diag.js';
import './views/pc.js';
import './views/sub.js';
import './views/sound.js';
import './views/probe.js';
import './views/astro.js';
import './views/gallery_gl.js';
import './views/gallery.js';
import './views/weather.js';
import './views/audit.js';
import './views/settings.js';

import './core/boot.js';
import './core/autopilot.js';
import './core/app.js';
