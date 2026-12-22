# AI Content Audit

Review published pages for redundant, outdated, or trivial content. Find exact duplicates and prioritize pages for review using age and optional traffic data. Administrators approve proposed changes before the module applies them. An AI draft leaves the published revision in place until a reviewer applies it.

## Requirements

Backdrop CMS 1.x, PHP 8.2 or later, and [AI](https://github.com/backdrop-contrib/ai). A text model is optional for the scan and required for AI summaries or draft edits. Exact duplicate detection works without AI Search.

[Draft Workflow](https://github.com/backdrop-contrib/draft_workflow) is required for AI drafts. Scans and reports work without it.

## Installation

1. Install and enable the module using the official [Backdrop CMS instructions](https://backdropcms.org/user-guide/modules).
2. Open **AI Content Audit** at `admin/config/ai/content-audit` and choose the content types to scan under **Settings**.
3. To create drafts, enable Draft Workflow for the content types that need them, and give reviewers its permissions to edit and activate drafts. An agent that only proposes drafts needs **Propose AI Content Audit drafts**.

Pages with Paragraphs content can only be drafted when the installed Paragraphs version keeps live item revisions during inactive node saves. Other pages stay available for manual review.

See the [module wiki](https://github.com/backdrop-contrib/ai_content_audit/wiki) for setup, use, and troubleshooting.

## Issues

Bugs and feature requests should be reported in the
[Issue Queue](https://github.com/backdrop-contrib/ai_content_audit/issues).

## Current Maintainer

[Justin Keiser](https://github.com/keiserjb)

## Credits

- Created for Backdrop CMS by [Justin Keiser](https://github.com/keiserjb).
- Developed with AI assistance.

## License

This project is GPL v2 software. See the LICENSE.txt file in this directory for
complete text.
