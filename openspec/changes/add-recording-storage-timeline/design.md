# Design

## Context

`web/AdminUi.cpp` serves the authenticated Recording Storage page and returns the
channel catalog and job snapshots from `GET /admin/api/recordings`. Each job's
`coverage` is the union of its track spans, with UTC timestamps serialized at
microsecond precision. A job can be Active during a gap. `loadRecordings()` in
`web/configuration.js` combines channel and job rows, including jobs whose source
is absent from the current catalog. It currently puts every coverage span in a
per-channel DOM list, even when the list is collapsed.

## Goals / Non-Goals

**Goals**

- Use one browser snapshot to render the existing table, the calendar, and the
  timeline. Keep DOM size bounded for dense archives.
- Make the date, coverage and exact intervals usable with pointer, touch, and
  keyboard input on the existing responsive administration page.

**Non-Goals**

- Browser playback, export, track-level browsing, and using the timeline to
  edit footage are outside this design.

## Decisions

### One panel for the selected channel

Add the panel in `web/pages/recordings.html`, style it in `web/app.css`, and
initialize it through the Recording Storage branch of `web/configuration.js`.
Use the channel order already produced for the table. Give the panel its own
channel selector, separate from the historical fill checkboxes, and replace the
table's expanded lists with total interval counts and empty summaries. One
timeline keeps the axis readable on narrow displays and fits the existing table
of channel controls.

Use month navigation with labeled date buttons and a latest-footage action.
Month navigation changes the calendar viewport. Selecting a date opens its
full-day timeline. On initial load, or if the selected channel disappears, use
the first channel with coverage and its latest covered date. Fall back to the
first channel and today when the archive is empty. Channel changes initiated
by the user preserve the date. Give marked dates a visible marker and an
accessible label that reports coverage.

### Local date boundaries and UTC arithmetic

Use the browser zone, as the fill form already does for local time input. Use
local calendar arithmetic to derive the UTC instants of the selected date and
the next date boundary. This accounts for offset changes, including 23-hour
and 25-hour days. Use local clock labels with offsets where times repeat.
Partition hour view into elapsed one-hour windows starting at the local day
boundary, with a final shorter window if needed.

Preserve API precision for comparisons and details. Parse the seconds and
fractional part to integer epoch microseconds and convert to browser dates for
calendar and clock labeling. Retain the fraction when formatting exact interval
details. For a window `[a,b)` and span `[start,end)`, draw the positive
intersection `[max(a,start), min(b,end))`. The start of a new date belongs to
that date. An interval ending on that boundary marks only dates before it.
Derive the latest covered date from the instant just before the last exclusive
end. The timeline and details use the same clipping calculation.

### Bounded rendering

Index sorted spans per channel for overlap queries. Determine calendar marks
from intersections with the visible month's day windows, so the browser can
display long histories without enumerating every covered date. Paint the
visible time window on one responsive canvas with a labeled HTML axis and
recorded/gap legend. Scale the bitmap for the device pixel ratio and redraw on
container resize. Position each segment by elapsed fraction of the window.
Use a paged text view for exact clipped endpoints, including for footage that
occupies less than one pixel. This keeps DOM growth independent of the number
of archive spans and works with the WebUI's same-origin assets and existing
Content Security Policy.

### Snapshot replacement

Recompute calendar marks and chart data after the same GET used on entry,
explicit Refresh, and after a successful recording action. Keep the selected
channel, selected date, and displayed month while the channel still exists.
Use the archive's published ends for active coverage. Order or serialize GETs
so an earlier response cannot overwrite a newer snapshot after a mutation.
Report a failed initial load separately from empty coverage. On a subsequent
failure, keep the previous snapshot visible and label it stale. If a POST
succeeds and its follow-up GET fails, report the saved action together with the
refresh failure. Manual Refresh can recover the view.

## Risks / Trade-offs

- Dense short intervals can exceed the visual resolution of a full-day chart.
  The hour view and paged exact boundaries allow inspection without altering
  the plotted durations.
- The API still returns all channel coverage in a single response. The proposed
  indexing and rendering bound browser DOM work to the view and keep the
  existing response contract.
- Displayed coverage for an Active job is as recent as the last successful GET.
  The existing Refresh action supplies a new snapshot.

## Migration Plan

Deploy or roll back with the application build that embeds the page assets.
Saved archives and server configuration can be used as-is.
