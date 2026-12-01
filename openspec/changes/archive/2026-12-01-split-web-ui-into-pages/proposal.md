# Proposal

## Why

The administration WebUI puts all nine sections in one long document. Sidebar links scroll to anchors, which makes switching between unrelated tasks slow and leaves the browser address tied to a position in the same document.

## What Changes

- Give all nine sidebar sections dedicated pages with ordinary links and a visible current-page indicator. Keep `/admin/` as the Overview entry point.
- Support direct links, reload and browser Back/Forward. Resolve existing section bookmarks to the corresponding page and return signed-out users to the requested section after successful sign-in.
- Show only the selected section in the main content area. Preserve the shared navigation and status controls, section workflows and protection for unsaved edits.

## Capabilities

### New Capabilities

- `web-ui-navigation` — Addressable administration pages, section navigation, sign-in return and draft protection during navigation.

### Modified Capabilities

## Impact

- Embedded page markup, JavaScript, CSS and asset registration in `web/` and `CMakeLists.txt`.
- Administration page routing, sign-in navigation, HTTP and browser regression checks, and WebUI documentation.
- Existing administration JSON APIs, configuration formats and ONVIF SOAP, discovery and media behavior retain their contracts.
