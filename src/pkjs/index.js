// 位置（スマホの位置情報か、設定ページで手入力したもの）と設定を時計へ送る。
// 時計は位置から日の出・日の入りを計算し、南半球なら月の欠け方を左右反転する。
var CONFIG_URL = 'https://pikaring.github.io/aviator-watch/config.html';
var SIX_HOURS = 6 * 60 * 60 * 1000;

function getConfig() {
  try {
    return JSON.parse(localStorage.getItem('config')) || {};
  } catch (e) {
    return {};
  }
}

function send(dict) {
  Pebble.sendAppMessage(dict, function() {}, function() { console.log('send failed'); });
}

function sendPosition() {
  var cfg = getConfig();
  if (cfg.source === 1 && !isNaN(cfg.lat) && !isNaN(cfg.lon)) {
    send({LATITUDE: Math.round(cfg.lat * 10000), LONGITUDE: Math.round(cfg.lon * 10000)});
    return;
  }
  navigator.geolocation.getCurrentPosition(function(pos) {
    send({
      LATITUDE: Math.round(pos.coords.latitude * 10000),
      LONGITUDE: Math.round(pos.coords.longitude * 10000)
    });
  }, function(err) {
    console.log('geolocation error: ' + err.message);
  }, {timeout: 30000, maximumAge: SIX_HOURS});
}

Pebble.addEventListener('ready', function() {
  sendPosition();
  setInterval(sendPosition, SIX_HOURS);
});

Pebble.addEventListener('showConfiguration', function() {
  var cfg = getConfig();
  var q = [];
  for (var k in cfg) {
    if (cfg.hasOwnProperty(k) && cfg[k] !== null) q.push(k + '=' + encodeURIComponent(cfg[k]));
  }
  // The version parameter keeps the browser from showing a cached old page
  q.push('v=' + new Date().getTime());
  Pebble.openURL(CONFIG_URL + '?' + q.join('&'));
});

Pebble.addEventListener('webviewclosed', function(e) {
  if (!e || !e.response || e.response === 'CANCELLED') return;
  var cfg;
  try {
    cfg = JSON.parse(decodeURIComponent(e.response));
  } catch (err) {
    console.log('Config parse error: ' + err);
    return;
  }
  localStorage.setItem('config', JSON.stringify(cfg));
  send({SHOW_SECONDS: cfg.seconds === 0 ? 0 : 1, SHOW_COMPASS: cfg.compass === 0 ? 0 : 1});
  setTimeout(sendPosition, 500);
});
