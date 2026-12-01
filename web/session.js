"use strict";
function replaceLegacyBookmark() {
  const overview = adminPages.get("overview");
  const target = adminPages.get(location.hash.slice(1));
  if (location.pathname === overview && target) location.replace(target);
}

replaceLegacyBookmark();
window.addEventListener("hashchange", replaceLegacyBookmark);

window.adminFetch = async (url, options = {}) => {
  const response = await fetch(url, {...options, credentials: "same-origin"});
  if (response.status === 401) {
    const page = [...adminPages].find(([, path]) => path === location.pathname)?.[0];
    const login = page && page !== "overview" ? `/admin/login?page=${page}` : "/admin/login";
    window.location.replace(login);
    throw new Error("Administrator sign-in required");
  }
  return response;
};
document.addEventListener("DOMContentLoaded", () => {
  document.getElementById("sign-out").addEventListener("click", async (event) => {
    const button = event.currentTarget;
    button.disabled = true;
    try {
      const response = await window.adminFetch("/admin/api/logout", {
        method: "POST", headers: {"X-ONVIF-Admin": "logout"}
      });
      if (response.ok) window.location.replace("/admin/login");
      else throw new Error("Sign-out failed");
    } catch {
      button.disabled = false;
      document.getElementById("notice").hidden = false;
      document.getElementById("notice").textContent = "Could not sign out. Please try again.";
    }
  });
});
