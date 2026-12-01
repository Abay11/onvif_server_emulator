# Design

## Context

`web/index.html` contains the sidebar, every section, and all dialogs. `web/app.js` renders status into Overview, Configuration, Network and Users, binds restart controls, and polls the journal. `web/configuration.js` initializes four sections, including Recording Storage through a fragment listener. The existing save code depends on some shared dialogs and on the configuration catalog. CMake embeds the assets in `AdminAssets.h`, and `web/AdminUi.cpp` registers routes on the server used by HTTP and HTTPS.

## Goals / Non-Goals

- Keep one shared administration layout and one source of truth for the registered page paths.
- Give each page explicit ownership of its markup, controls and polling. Retain build-time asset embedding and use the current administration JSON APIs and session model.

## Decisions

### Serve complete documents from the embedded WebUI

Use a shared HTML shell and embedded section fragments. Define a fixed page table in the administration UI with each page's canonical route, label, content and scripts. Use it to register exact GET routes and render the sidebar, title and active link with `aria-current="page"`. Assemble documents from trusted built-in markup and metadata. Keep asset URLs absolute, retain the skip link and existing narrow layout, and put shared notice and connection elements in the shell. Use the existing HTML response headers and administrator session check on each page, and record successful page visits through the existing coalesced WebUI journal path.

CMake tracks the shell and page fragments as configure dependencies, so the documented source-built binary serves the full UI without runtime asset mounts. Duplicated static HTML would require synchronizing the shell across nine documents. Client-side routing would introduce explicit history, focus and lifecycle management. Browser document navigation provides those behaviors for the selected route structure.

### Scope existing initialization to the selected document

Run the shared status and session logic on every protected page. Use the status response to update the shell and render section data only where its target exists. Preserve the current placement of profile and service tables, active network settings and active authentication scheme. Initialize the configuration catalog, channel editor, network forms, recording controls, detector editor and journal only where used. Reuse the shared configuration requests and validation helpers. Load recordings on entry, and bind journal polling and filters only on the journal page. Keep restart confirmation and reconnect behavior in System, and keep restart-required messages reachable from the editors that produce them.

Retain the existing editors' dirty-state and discard behavior, extending the detector editor's dirty-state guard to document navigation. Use the browser's unload confirmation for dirty documents and allow the document to leave cleanly after saving. Verify that cancelling navigation leaves all draft fields intact and that page history traversal runs the appropriate initialization and refresh behavior.

### Keep sign-in and bookmark navigation local

Carry a fixed registered page identifier to sign-in for protected direct links and for API-driven session expiry. Resolve it by exact match against known pages, with Overview as the fallback. Keep plain sign-in as an Overview entry point and retain sign-out behavior. Preserve the current cookie and request checks.

Map the former section fragments to canonical paths using client-side code because URL fragments are available to the browser. Handle the root entry and the sign-in flow so old links work in both session states. Replace the legacy URL in browser history to avoid an extra Back step. Keep the in-page skip link available for keyboard navigation.

## Risks / Trade-offs

- Missing nodes can cause an exception halfway through initialization. Test every rendered page with JavaScript enabled and exercise controls that used to depend on markup in another section.
- A full document transition discards local editor state after the administrator confirms. Bind the guard to the existing dirty state and check both cancellation and successful saves.
- A sign-in return value enters through a browser URL. Resolve only known page identifiers to fixed local paths and cover invalid destinations in browser tests.
- Always-on journal and detector requests would waste work across pages. Keep their timers with the corresponding section and check the requests observed after navigation.

## Migration Plan

Build and deploy the updated executable using the existing configuration files. Update documentation and tests to use canonical page links, and keep bookmark handling in the new build. Rollback consists of redeploying the previous executable with the existing configuration files.
