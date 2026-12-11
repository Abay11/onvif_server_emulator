# web-ui-navigation Specification

## Purpose

Let administrators open and share links to individual WebUI sections and move between them using standard browser navigation.

## Requirements

### Requirement: Addressable administration pages

The WebUI SHALL serve each sidebar section as a separate HTML page at its canonical path. Each page SHALL contain only the requested section in its main content, provide a section-specific document title and main heading, and mark the matching sidebar link as the current page.

#### Scenario: Open each canonical route

- **WHEN** an authenticated administrator opens any path in the table
- **THEN** the page displays the corresponding section

| Sidebar section | Path |
| --- | --- |
| Overview | `/admin/` |
| Configuration | `/admin/configuration` |
| NVR Channels | `/admin/channels` |
| Network configuration | `/admin/network` |
| Users & authentication | `/admin/users` |
| Recording Storage | `/admin/recordings` |
| PTZ | `/admin/ptz` |
| Input / Output | `/admin/io` |
| Detectors | `/admin/detectors` |
| Event journal | `/admin/journal` |
| System | `/admin/system` |

#### Scenario: Navigate from the sidebar

- **WHEN** an authenticated administrator selects Detectors from the Configuration page
- **THEN** the browser loads `/admin/detectors` as a new document and shows Detectors as the only main section and the current sidebar item

#### Scenario: Open a direct link and use browser history

- **WHEN** an authenticated administrator opens a section URL directly, follows a sidebar link, and uses Back, Forward or Reload
- **THEN** each action displays the section matching the browser URL

### Requirement: Existing administration bookmarks

The WebUI SHALL keep `/admin` as an entry point to Overview and resolve the nine previously used section fragments on `/admin/` to their matching canonical paths. Unrecognized fragments SHALL leave the user on Overview.

#### Scenario: Open an old network bookmark

- **WHEN** an administrator visits `/admin/#network`
- **THEN** the browser displays Network configuration at `/admin/network`, after signing in if necessary

### Requirement: Administrator sign-in for direct links

Section pages SHALL require an enabled administrator's session. A visitor sent to sign-in from a section page SHALL return to that section after successful sign-in. The WebUI SHALL accept only known local section destinations for this return and SHALL use Overview as the fallback.

#### Scenario: Sign in from a direct System link

- **WHEN** a visitor without a valid session opens `/admin/system` and successfully signs in
- **THEN** the browser opens `/admin/system` under the new session

#### Scenario: Ignore an invalid return destination

- **WHEN** a visitor successfully signs in with a return destination outside the known WebUI pages
- **THEN** the browser opens `/admin/`

#### Scenario: Sign in from a direct PTZ link

- **WHEN** a visitor without a valid session opens `/admin/ptz` and successfully signs in
- **THEN** the browser opens the PTZ page under the new session

#### Scenario: Sign in from a direct Input / Output link

- **WHEN** a visitor without a valid session opens `/admin/io` and successfully signs in
- **THEN** the browser opens Input / Output under the new session

### Requirement: Preserve unsaved edits during navigation

The WebUI SHALL request confirmation before sidebar navigation would discard unsaved settings, detector edits, PTZ edits, or I/O edits. Cancelling SHALL keep the user on the same page with the draft intact. After a successful save with no remaining unsaved edits, a sidebar transition SHALL proceed without a discard prompt.

#### Scenario: Cancel navigation with an unsaved channel draft

- **WHEN** an administrator modifies a channel, selects another sidebar page, and cancels the discard prompt
- **THEN** NVR Channels remains open at the same URL with the draft intact

#### Scenario: Confirm navigation with unsaved detector edits

- **WHEN** an administrator changes a detector rule without saving and confirms leaving the page
- **THEN** the requested page opens and the detector settings remain at their last saved values

#### Scenario: Cancel navigation with an unsaved PTZ tour

- **WHEN** the administrator changes a PTZ tour, starts sidebar navigation, and cancels the discard prompt
- **THEN** the PTZ page remains open with the same selection and tour draft

#### Scenario: Cancel navigation with an unsaved wiring draft

- **WHEN** an administrator edits virtual wiring, starts sidebar navigation, and cancels the discard prompt
- **THEN** Input / Output retains the draft and continues displaying live state

### Requirement: Section-specific activity

Each page SHALL initialize the controls and background updates for its own section and retain shared session and reachability controls.

#### Scenario: Leave the Event journal page

- **WHEN** an administrator leaves Event journal for Recording Storage
- **THEN** the new page loads the recording controls and makes no journal polling requests

#### Scenario: Leave the PTZ page

- **WHEN** an administrator leaves the PTZ page for another section
- **THEN** PTZ status refresh stops and the destination initializes its own controls

#### Scenario: Leave the Input / Output page

- **WHEN** an administrator leaves Input / Output for another section
- **THEN** I/O status refresh stops and the destination initializes its own controls
