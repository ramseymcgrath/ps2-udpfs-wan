// Applies the saved theme before the first paint so the page does not flash.
(function () {
  try {
    var t = localStorage.getItem('udpfsd.theme');
    if (t === 'light' || t === 'dark') document.documentElement.setAttribute('data-theme', t);
  } catch (e) { /* storage blocked: follow the OS preference */ }
})();
