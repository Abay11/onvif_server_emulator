# Spec Delta

## ADDED Requirements

### Requirement: Browse channel coverage by date

Recording Storage SHALL provide a channel selector and a monthly calendar that marks dates whose local day overlaps the selected channel's published archive coverage. The administrator SHALL be able to browse months, select a date with or without footage, and jump to the latest date with footage for the selected channel. Browsing coverage SHALL be independent of channel selection for historical fill.

#### Scenario: Open a historical archive

- **WHEN** Recording Storage opens with footage available only on past dates
- **THEN** it selects the first channel with coverage in the displayed channel order and opens that channel's latest date with footage in the browser's local time zone

#### Scenario: Open an empty archive

- **WHEN** Recording Storage opens with channels but no footage
- **THEN** it selects the first channel and today's local date and reports that the channel has no footage
- **WHEN** there are no channels
- **THEN** the panel reports that no channels are available

#### Scenario: Inspect another channel or month

- **WHEN** the administrator moves to a different calendar month and selects a date
- **THEN** the timeline displays that date
- **WHEN** the administrator selects another channel
- **THEN** the calendar marks and timeline update for that channel while the selected date and historical fill selection are preserved

#### Scenario: Mark coverage at local midnight

- **WHEN** a recorded interval overlaps two local dates and ends exactly at the start of a third
- **THEN** the calendar marks the first two dates and excludes the third unless another interval overlaps it

### Requirement: Inspect interval coverage on a time scale

Recording Storage SHALL show the selected date on a labeled time axis in the browser's local time zone. It SHALL draw filled segments proportional to the elapsed time covered by the published intervals, clipped to the visible window, with gaps left empty. It SHALL provide a full-day view, an hour view, and keyboard-accessible text details with exact start and end times for the visible portions of each interval.

#### Scenario: Find short recordings separated by gaps

- **WHEN** a selected date contains two short intervals separated by a gap
- **THEN** the hour view plots the two intervals at their respective positions with the gap between them
- **AND** the administrator can read each interval's boundaries without relying on pointer hover or color

#### Scenario: Inspect a daylight-saving transition

- **WHEN** the selected date is shortened or lengthened by a time-zone offset change
- **THEN** the full-day scale spans the actual elapsed time between the two local date boundaries
- **AND** repeated local times are distinguishable by offset in the labels or time details

#### Scenario: Select a day without footage

- **WHEN** the administrator selects a date outside the selected channel's coverage
- **THEN** the timeline remains on that date and reports that the date has no footage

### Requirement: Refresh the coverage view from recording state

Recording Storage SHALL update the calendar and timeline from the latest successful coverage response on entry, on Refresh, and after a successful Start, Stop, Fill, or Clear. While the selected channel remains available, the page SHALL preserve the selected channel and date across those updates. If coverage cannot be refreshed, the page SHALL report that failure and identify any previously loaded coverage as stale.

#### Scenario: Refresh a filled or cleared day in place

- **WHEN** the administrator fills the selected date and the refreshed coverage includes that footage
- **THEN** the calendar and timeline display the new coverage for that date
- **WHEN** the administrator clears that Idle channel and the refreshed coverage is empty
- **THEN** the mark and filled segments disappear and the selected date remains visible

#### Scenario: Refresh while recording is Active

- **WHEN** a successful refresh reports an Active job whose archive has a gap
- **THEN** that gap remains empty on the timeline and the displayed end is bounded by the reported coverage

#### Scenario: Recover from a failed refresh

- **WHEN** a refresh fails after a view has loaded
- **THEN** the current view remains available with a stale indication
- **WHEN** a later refresh succeeds
- **THEN** the view reflects the new archive response and the stale indication clears
