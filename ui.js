// Looks only: closes the phone menu after a jump and fades content in on scroll. The page is complete without it.
const menu = document.querySelector('.menu[popover]');
if (menu && menu.hidePopover) menu.addEventListener('click', e => {
  if (e.target.closest('a') && menu.matches(':popover-open')) menu.hidePopover();
});
if ('IntersectionObserver' in window && !matchMedia('(prefers-reduced-motion: reduce)').matches) {
  // The tall top margin also counts what a jump link has skipped past.
  const seen = new IntersectionObserver(entries => entries.forEach(({ isIntersecting, target }) => {
    if (!isIntersecting) return;
    target.classList.add('in');
    seen.unobserve(target);
  }), { rootMargin: '99999px 0px -80px' });
  document.querySelectorAll('.head,.apps,.diagram,.steps li,.card,.shots figure,.two>div,.people,.closing .actions').forEach(el => {
    if (el.getBoundingClientRect().top < innerHeight) return;
    const nth = [...el.parentElement.children].indexOf(el) % 3;
    if (el.matches('.card,.shots figure,.two>div')) el.style.setProperty('--delay', nth * 0.05 + 's');
    el.classList.add('reveal');
    seen.observe(el);
  });
}
