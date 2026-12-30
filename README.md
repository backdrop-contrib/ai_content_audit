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

### Traffic data (optional)

Upload a GA4 "Pages and screens" CSV under **Settings**, or connect Google Analytics 4 for a daily import. New data takes effect with the next scan.

Google requires a Google Cloud project for any program that reads GA4 data. The project is free: the Analytics Data API has no charge, no billing account is needed, and nothing is hosted there. An existing project works too, such as the one behind a Gemini API key. Without a project, use the CSV upload.

1. In a Google Cloud project, turn on the **Google Analytics Data API**. Create a service account and download its JSON key. Some Google Workspace organizations block key downloads. If you see that error, a Google Cloud organization administrator must allow them.
2. In Google Analytics, open **Admin → Property access management** and add the service account email as a **Viewer**.
3. In Backdrop, add a key that holds the whole JSON file. The File provider, with a file outside the web root, keeps the secret out of configuration.
4. On the audit **Settings** tab, choose **Google Analytics 4**, enter the numeric property ID, select the key, and click **Save and import now**.

Cron then imports pageviews once a day, even when automatic scans are off. If an import fails, the previous data stays and the error is logged. The import adds up all hostnames in the property, so use a property that covers only this site.

A module with another analytics source can load `includes/ai_content_audit.traffic.inc` and call `ai_content_audit_save_traffic($views, $source)` with pageviews keyed by path. Leave the source setting on **CSV upload** so that cron does not replace the data.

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
