// The guide's title leads back to the first page of the site, which mdBook has no setting for.
(function () {
  var title = document.querySelector('.menu-title');
  if (!title || title.querySelector('a')) { return; }
  var home = document.createElement('a');
  home.href = '/';
  home.className = 'menu-title-home';
  home.textContent = title.textContent;
  title.textContent = '';
  title.appendChild(home);
})();
