// Opal — site vitrine
// Dépôt GitHub d'Opal (le bouton GitHub et le téléchargement de la dernière release en dépendent).
const REPO = "vuander/Opal";

const repoUrl = `https://github.com/${REPO}`;
const releasesUrl = `${repoUrl}/releases/latest`;
const configured = !REPO.startsWith("TON-PSEUDO");

// ---- liens GitHub / téléchargement
document.querySelectorAll("[data-repo-link]").forEach(a => (a.href = configured ? repoUrl : "https://github.com/Jonzu00/GlassPlayer"));
// Par défaut les boutons mènent à la section téléchargement (ou aux releases) ; loadRelease() met le lien direct.
document.querySelectorAll("[data-download]").forEach(a => (a.href = configured ? releasesUrl : "#download"));

const setInfo = text => document.querySelectorAll("[data-release-info]").forEach(p => (p.textContent = text));
const setDownload = (url, fileName) => document.querySelectorAll("[data-download]").forEach(a => {
  a.href = url;
  if (fileName) a.setAttribute("download", fileName); else a.removeAttribute("download");
});
const mb = bytes => `${(bytes / 1048576).toFixed(0)} Mo`;
const frDate = d => new Date(d).toLocaleDateString("fr-FR", { day: "numeric", month: "long", year: "numeric" });

// .zip hébergé à côté du site (créé par scripts/package.ps1) : marche même sans release GitHub.
async function loadLocalBuild() {
  try {
    const res = await fetch("downloads/latest.json", { cache: "no-store" });
    if (!res.ok) return false;
    const info = await res.json();
    setDownload("downloads/Opal-win64.zip", `Opal-${info.version}-win64.zip`);
    setInfo(`Version ${info.version} · ${mb(info.size)} · ${frDate(info.date)}`);
    return true;
  } catch { return false; }
}

// Dernière release GitHub : lien direct vers le .zip, numéro de version et taille.
async function loadRelease() {
  if (!configured) {
    if (!(await loadLocalBuild())) setInfo("Bientôt disponible sur GitHub");
    return;
  }
  try {
    const res = await fetch(`https://api.github.com/repos/${REPO}/releases/latest`, { headers: { Accept: "application/vnd.github+json" } });
    if (!res.ok) throw new Error(res.status);
    const rel = await res.json();
    const asset = (rel.assets || []).find(a => /\.zip$/i.test(a.name)) || (rel.assets || [])[0];
    if (!asset) throw new Error("no asset");
    setDownload(asset.browser_download_url);
    setInfo(`Version ${rel.tag_name} · ${mb(asset.size)}${rel.published_at ? " · " + frDate(rel.published_at) : ""}`);
  } catch {
    if (!(await loadLocalBuild())) setInfo("Dernière version sur GitHub");
  }
}
loadRelease();

// ---- apparition au défilement
const io = new IntersectionObserver(entries => {
  for (const e of entries) if (e.isIntersecting) { e.target.classList.add("in"); io.unobserve(e.target); }
}, { threshold: 0.12, rootMargin: "0px 0px -40px 0px" });
document.querySelectorAll(".reveal").forEach((el, i) => {
  el.style.transitionDelay = `${(i % 3) * 70}ms`;
  io.observe(el);
});

// ---- reflet qui suit la souris sur les cartes
document.querySelectorAll(".card").forEach(card => {
  card.addEventListener("pointermove", e => {
    const r = card.getBoundingClientRect();
    card.style.setProperty("--mx", `${e.clientX - r.left}px`);
    card.style.setProperty("--my", `${e.clientY - r.top}px`);
  });
});

// ---- légère inclinaison de l'aperçu de l'app selon la souris
const mock = document.querySelector(".mock");
const wrap = document.querySelector(".mock-wrap");
if (mock && wrap && matchMedia("(pointer: fine)").matches && !matchMedia("(prefers-reduced-motion: reduce)").matches) {
  wrap.addEventListener("pointermove", e => {
    const r = wrap.getBoundingClientRect();
    const x = (e.clientX - r.left) / r.width - 0.5, y = (e.clientY - r.top) / r.height - 0.5;
    mock.style.transform = `rotateY(${x * 8 - 3}deg) rotateX(${-y * 6 + 1}deg)`;
  });
  wrap.addEventListener("pointerleave", () => (mock.style.transform = ""));
}
