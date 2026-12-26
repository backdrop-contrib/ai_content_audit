<?php

/**
 * @file
 * AI agent tool definitions and execute callbacks for AI Content Audit.
 *
 * Exposes a set of structured tools an AI agent (via the AI Agents module)
 * can call to inspect audit state and stage actions for admin approval. All
 * write tools either require approval or stage an action for the Action Queue.
 * Proposing an edit creates an inactive revision and leaves live content in place.
 *
 * Tools (registered via hook_ai_tools in the module file):
 *   - audit_list_clusters     — list clusters from the latest run.
 *   - audit_get_cluster       — full cluster detail incl. candidate scores.
 *   - audit_list_runs         — recent scan runs.
 *   - audit_trigger_scan      — kick off a scan batch.
 *   - audit_propose_action    — propose prune/merge/retire/flag for one candidate.
 *   - audit_get_node_content  — read current node fields + lifecycle analysis,
 *                                surface the primary editable target context.
 *   - audit_list_findings    — list per-page ROT findings.
 *   - audit_propose_edit     — save an inactive revision for editorial review.
 *
 * Field-level helpers (set_text_field_value, set_paragraph_target_value,
 * pick_primary_edit_target, normalize_text_for_compare, etc.) live in
 * ai_content_audit.fields.inc and are loaded here at the top of the file so
 * any execute callback in this file can use them without further loads.
 */

module_load_include('inc', 'ai_content_audit', 'includes/ai_content_audit.fields');

/**
 * Returns tool definitions for content audit operations.
 */
function ai_content_audit_ai_tools_definitions() {
  return [
    'audit_list_clusters' => [
      'definition' => [
        'type' => 'function',
        'function' => [
          'name' => 'audit_list_clusters',
          'description' => 'List content audit clusters from the most recent run, ordered by composite score descending. Returns cluster id, topic, recommended action, scores, and source count.',
          'parameters' => [
            'type' => 'object',
            'properties' => [
              'run_id' => [
                'type' => 'string',
                'description' => 'Specific run ID to filter by. Leave empty for all clusters from the latest run.',
              ],
              'review_state' => [
                'type' => 'string',
                'description' => 'Filter by review state: pending, dismissed, actioned.',
              ],
              'limit' => [
                'type' => 'integer',
                'description' => 'Maximum number of clusters to return (default 10, max 50).',
              ],
            ],
            'required' => [],
          ],
        ],
      ],
      'execute' => 'ai_content_audit_execute_list_clusters',
      'module' => 'ai_content_audit',
      'category' => 'content_audit',
      'operation' => 'read',
      'permission' => 'administer ai content audit',
    ],

    'audit_get_cluster' => [
      'definition' => [
        'type' => 'function',
        'function' => [
          'name' => 'audit_get_cluster',
          'description' => 'Get full details for a content cluster including all candidate nodes, scores, and the LLM summary.',
          'parameters' => [
            'type' => 'object',
            'properties' => [
              'cluster_id' => [
                'type' => 'integer',
                'description' => 'The cluster CID.',
              ],
            ],
            'required' => ['cluster_id'],
          ],
        ],
      ],
      'execute' => 'ai_content_audit_execute_get_cluster',
      'module' => 'ai_content_audit',
      'category' => 'content_audit',
      'operation' => 'read',
      'permission' => 'administer ai content audit',
    ],

    'audit_list_runs' => [
      'definition' => [
        'type' => 'function',
        'function' => [
          'name' => 'audit_list_runs',
          'description' => 'List recent content audit scan runs with their status, node count, and cluster count.',
          'parameters' => [
            'type' => 'object',
            'properties' => [
              'limit' => [
                'type' => 'integer',
                'description' => 'Maximum runs to return (default 10).',
              ],
            ],
            'required' => [],
          ],
        ],
      ],
      'execute' => 'ai_content_audit_execute_list_runs',
      'module' => 'ai_content_audit',
      'category' => 'content_audit',
      'operation' => 'read',
      'permission' => 'administer ai content audit',
    ],

    'audit_trigger_scan' => [
      'definition' => [
        'type' => 'function',
        'function' => [
          'name' => 'audit_trigger_scan',
          'description' => 'Trigger a content audit scan immediately. Returns the run_id and initial results.',
          'parameters' => [
            'type' => 'object',
            'properties' => [
              'batch_size' => [
                'type' => 'integer',
                'description' => 'Number of nodes to include in this scan (default 50, max 200).',
              ],
              'profile' => [
                'type' => 'string',
                'description' => 'Audit profile name. Defaults to "default".',
              ],
            ],
            'required' => [],
          ],
        ],
      ],
      'execute' => 'ai_content_audit_execute_trigger_scan',
      'module' => 'ai_content_audit',
      'category' => 'content_audit',
      'operation' => 'write',
      'permission' => 'administer ai content audit',
    ],

    'audit_propose_action' => [
      'definition' => [
        'type' => 'function',
        'function' => [
          'name' => 'audit_propose_action',
          'description' => 'Propose an action for a specific candidate node within a cluster. Action must be one of: prune, flag_for_review, dismiss. Does not execute — requires admin approval.',
          'parameters' => [
            'type' => 'object',
            'properties' => [
              'acid' => [
                'type' => 'integer',
                'description' => 'The candidate ACID (from audit_get_cluster results).',
              ],
              'action' => [
                'type' => 'string',
          'description' => 'Action to propose: prune (unpublish), retire (unpublish stale trivial content), merge (consolidate into canonical), review (flag for human review), edit_queued (admin will manually edit), ignored (no action needed), dismiss.',
          'enum' => ['prune', 'retire', 'flag_for_review', 'merge', 'review', 'edit_queued', 'ignored', 'dismiss'],
              ],
              'reason' => [
                'type' => 'string',
                'description' => 'Brief explanation of why this action is recommended.',
              ],
            ],
            'required' => ['acid', 'action', 'reason'],
          ],
        ],
      ],
      'execute' => 'ai_content_audit_execute_propose_action',
      'module' => 'ai_content_audit',
      'category' => 'content_audit',
      'operation' => 'write',
      'permission' => 'administer ai content audit',
    ],

    'audit_get_node_content' => [
      'definition' => [
        'type' => 'function',
        'function' => [
          'name' => 'audit_get_node_content',
          'description' => 'Read the current title, text fields, and ai_content_lifecycle analysis for a node. The lifecycle.issues field lists problems found on the page, each with a type, severity, exact quote, and explanation. Use it when drafting proposed edits or classifying ROT. When lifecycle.is_current is false, the page has changed since its last check or was never checked in this form, so confirm its analysis against the text.',
          'parameters' => [
            'type' => 'object',
            'properties' => [
              'nid' => [
                'type' => 'integer',
                'description' => 'The node ID to read.',
              ],
            ],
            'required' => ['nid'],
          ],
        ],
      ],
      'execute' => 'ai_content_audit_execute_get_node_content',
      'module' => 'ai_content_audit',
      'category' => 'content_audit',
      'operation' => 'read',
      'requirements' => 'ai_content_audit_can_propose_drafts',
    ],

    'audit_list_findings' => [
      'definition' => [
        'type' => 'function',
        'function' => [
          'name' => 'audit_list_findings',
          'description' => 'List the highest priority pending page findings from the latest completed scan, including pages outside duplicate clusters. Each finding has a reason and the most similar page, if any. Read an individual page with audit_get_node_content before suggesting an edit.',
          'parameters' => [
            'type' => 'object',
            'properties' => [
              'recommended_action' => [
                'type' => 'string',
                'description' => 'Filter to one recommendation, such as refresh. Omit to return everything except pages to keep. "refresh" means that a content check found a problem.',
                'enum' => ['refresh', 'review', 'retire', 'prune', 'merge', 'keep'],
              ],
              'limit' => [
                'type' => 'integer',
                'description' => 'Maximum findings to return (default 10, max 50).',
              ],
            ],
            'required' => [],
          ],
        ],
      ],
      'execute' => 'ai_content_audit_execute_list_findings',
      'module' => 'ai_content_audit',
      'category' => 'content_audit',
      'operation' => 'read',
      'requirements' => 'ai_content_audit_can_propose_drafts',
    ],

    'audit_propose_edit' => [
      'definition' => [
        'type' => 'function',
        'function' => [
          'name' => 'audit_propose_edit',
          'description' => 'Save proposed text edits to a node as a draft revision so an admin can review the diff and approve or reject. Call audit_get_node_content first to read current content and lifecycle.issues. Improve the page with proposed_edits and proposed_title, and leave other text alone. When a change needs a fact that is not on the page, do not guess: name the missing fact in the reason.',
          'parameters' => [
            'type' => 'object',
            'properties' => [
              'nid' => [
                'type' => 'integer',
                'description' => 'The node ID to edit.',
              ],
              'acid' => [
                'type' => 'integer',
                'description' => 'Candidate ID for duplicate sets. Omit for a pending page finding from audit_list_findings.',
              ],
              'expected_vid' => [
                'type' => 'integer',
                'description' => 'Current revision ID (vid) returned by audit_get_node_content.',
              ],
              'proposed_title' => [
                'type' => 'string',
                'description' => 'Proposed new title. Omit to keep existing title.',
              ],
              'proposed_edits' => [
                'type' => 'array',
                'description' => 'Preferred way to change text. Each edit replaces one passage and leaves the rest of the page as it is. Edits can be in different fields.',
                'items' => [
                  'type' => 'object',
                  'properties' => [
                    'find' => [
                      'type' => 'string',
                      'description' => 'Passage copied character for character from primary_edit_target, fields, or paragraph_targets, including HTML. It must appear there exactly once.',
                    ],
                    'replace' => [
                      'type' => 'string',
                      'description' => 'Replacement text. Keep images and embeds. Use only link addresses that are on the page.',
                    ],
                  ],
                  'required' => ['find', 'replace'],
                ],
              ],
              'proposed_body' => [
                'type' => 'string',
                'description' => 'Complete replacement for the body text. Use only when small edits cannot fix the page. Omit to keep existing body.',
              ],
              'proposed_summary' => [
                'type' => 'string',
                'description' => 'Proposed new body summary. Omit to keep existing summary.',
              ],
              'reason' => [
                'type' => 'string',
                'description' => 'Brief explanation of what was changed and why.',
              ],
            ],
            'required' => ['nid', 'expected_vid', 'reason'],
          ],
        ],
      ],
      'execute' => 'ai_content_audit_execute_propose_edit',
      'module' => 'ai_content_audit',
      'category' => 'content_audit',
      'operation' => 'propose',
      'requirements' => 'ai_content_audit_can_propose_drafts',
    ],

    'audit_classify_rot' => [
      'definition' => [
        'type' => 'function',
        'function' => [
          'name' => 'audit_classify_rot',
          'description' => 'Set the ROT (Redundant, Outdated, Trivial) classification for a cluster after reviewing its content. Use audit_get_node_content to read pages before classifying. The heuristic pre-fills rot_type from scores alone — use this tool to correct it based on actual content.',
          'parameters' => [
            'type' => 'object',
            'properties' => [
              'cluster_id' => [
                'type' => 'integer',
                'description' => 'The cluster CID to classify.',
              ],
              'rot_type' => [
                'type' => 'string',
                'description' => 'ROT classification: redundant (near-identical, both recent), outdated (same topic but years apart — old page needs updating or archiving), trivial (low value, loosely related), redundant_outdated (duplicate AND stale), review (unclear — needs human).',
                'enum' => ['redundant', 'outdated', 'trivial', 'redundant_outdated', 'review'],
              ],
              'reason' => [
                'type' => 'string',
                'description' => 'Brief explanation of why this ROT classification was chosen.',
              ],
            ],
            'required' => ['cluster_id', 'rot_type'],
          ],
        ],
      ],
      'execute' => 'ai_content_audit_execute_classify_rot',
      'module' => 'ai_content_audit',
      'category' => 'content_audit',
      'operation' => 'write',
      'permission' => 'administer ai content audit',
    ],

    'audit_dismiss_cluster' => [
      'definition' => [
        'type' => 'function',
        'function' => [
          'name' => 'audit_dismiss_cluster',
          'description' => 'Mark a cluster as dismissed — the overlap is intentional or not actionable.',
          'parameters' => [
            'type' => 'object',
            'properties' => [
              'cluster_id' => [
                'type' => 'integer',
                'description' => 'The cluster CID to dismiss.',
              ],
              'reason' => [
                'type' => 'string',
                'description' => 'Why this cluster is being dismissed.',
              ],
            ],
            'required' => ['cluster_id'],
          ],
        ],
      ],
      'execute' => 'ai_content_audit_execute_dismiss_cluster',
      'module' => 'ai_content_audit',
      'category' => 'content_audit',
      'operation' => 'write',
      'permission' => 'administer ai content audit',
    ],
  ];
}

/**
 * Execute: list clusters.
 */
function ai_content_audit_execute_list_clusters(array $args) {
  $limit = min(50, max(1, (int) (!empty($args['limit']) ? $args['limit'] : 10)));
  $query = db_select('ai_content_audit_cluster', 'c')
    ->fields('c')
    ->orderBy('c.composite_score', 'DESC')
    ->range(0, $limit);

  if (!empty($args['run_id'])) {
    $query->condition('c.run_id', $args['run_id']);
  }
  else {
    $latest = ai_content_audit_latest_cluster_run_id();
    if ($latest) {
      $query->condition('c.run_id', $latest);
    }
    else {
      $query->condition('c.cid', 0);
    }
  }

  if (!empty($args['review_state'])) {
    $query->condition('c.review_state', $args['review_state']);
  }

  $rows = $query->execute()->fetchAllAssoc('cid', PDO::FETCH_ASSOC);
  if (empty($rows)) {
    return ['clusters' => [], 'message' => 'No clusters found. Run audit_trigger_scan first.'];
  }

  $output = [];
  foreach ($rows as $row) {
    $output[] = [
      'cluster_id' => (int) $row['cid'],
      'topic_label' => $row['topic_label'],
      'source_count' => (int) $row['source_count'],
      'similarity_score' => round((float) $row['similarity_score'], 3),
      'age_score' => round((float) $row['age_score'], 3),
      'composite_score' => round((float) $row['composite_score'], 3),
      'recommended_action' => $row['recommended_action'],
      'review_state' => $row['review_state'],
      'run_id' => $row['run_id'],
    ];
  }

  return ['clusters' => $output, 'count' => count($output)];
}

/**
 * Execute: get cluster detail.
 */
function ai_content_audit_execute_get_cluster(array $args) {
  $cid = (int) (!empty($args['cluster_id']) ? $args['cluster_id'] : 0);
  if (!$cid) {
    return ['error' => 'cluster_id required'];
  }

  $cluster = ai_content_audit_load_cluster($cid);
  if (!$cluster) {
    return ['error' => "Cluster $cid not found."];
  }

  $candidates = ai_content_audit_load_candidates($cid);

  // Bulk-load lifecycle data for all nids in this cluster.
  $all_nids = array_column($candidates, 'nid');
  $lifecycle_map = [];
  if (!empty($all_nids) && module_exists('ai_content_lifecycle') && db_table_exists('content_lifecycle')) {
    $rows = db_query(
      'SELECT entity_id, review_status, ai_results, changed FROM {content_lifecycle} WHERE entity_type = :type AND entity_id IN (:nids)',
      [':type' => 'node', ':nids' => $all_nids]
    );
    foreach ($rows as $row) {
      $lifecycle_map[(int) $row->entity_id] = [
        'review_status' => $row->review_status,
        'ai_analysis'   => $row->ai_results,
        'analyzed_date' => $row->changed ? date('Y-m-d', $row->changed) : '',
      ];
    }
  }

  $candidate_list = [];
  foreach ($candidates as $c) {
    $nid = (int) $c['nid'];
    $candidate_list[] = [
      'acid'             => (int) $c['acid'],
      'nid'              => $nid,
      'title'            => $c['title'],
      'bundle'           => $c['bundle'],
      'is_canonical'     => (bool) $c['is_canonical'],
      'task_type'        => $c['task_type'],
      'status'           => $c['status'],
      'similarity_score' => round((float) $c['similarity_score'], 3),
      'url'              => url('node/' . $nid, ['absolute' => TRUE]),
      'lifecycle'        => isset($lifecycle_map[$nid]) ? $lifecycle_map[$nid] : null,
    ];
  }

  return [
    'cluster_id'         => (int) $cluster['cid'],
    'topic_label'        => $cluster['topic_label'],
    'rot_type'           => isset($cluster['rot_type']) ? $cluster['rot_type'] : '',
    'canonical_nid'      => (int) $cluster['canonical_nid'],
    'source_count'       => (int) $cluster['source_count'],
    'similarity_score'   => round((float) $cluster['similarity_score'], 3),
    'age_score'          => round((float) $cluster['age_score'], 3),
    'composite_score'    => round((float) $cluster['composite_score'], 3),
    'recommended_action' => $cluster['recommended_action'],
    'review_state'       => $cluster['review_state'],
    'llm_summary'        => $cluster['llm_summary'] ?: '',
    'candidates'         => $candidate_list,
  ];
}

/**
 * Execute: list runs.
 */
function ai_content_audit_execute_list_runs(array $args) {
  $limit = min(20, max(1, (int) (!empty($args['limit']) ? $args['limit'] : 10)));
  $query = db_select('ai_content_audit_run', 'r');
  $query->fields('r');
  $query->orderBy('started', 'DESC');
  $query->range(0, $limit);
  $runs = $query->execute()->fetchAllAssoc('rid', PDO::FETCH_ASSOC);
  $output = [];
  foreach ($runs as $run) {
    $output[] = [
      'run_id' => $run['run_id'],
      'profile' => $run['profile'],
      'status' => $run['status'],
      'node_count' => (int) $run['node_count'],
      'cluster_count' => (int) $run['cluster_count'],
      'started' => date('Y-m-d H:i:s', $run['started']),
      'finished' => $run['finished'] ? date('Y-m-d H:i:s', $run['finished']) : '',
    ];
  }
  return ['runs' => $output];
}

/**
 * Execute: trigger scan.
 */
function ai_content_audit_execute_trigger_scan(array $args) {
  module_load_include('inc', 'ai_content_audit', 'includes/ai_content_audit.scanner');

  $batch_size = min(200, max(10, (int) (!empty($args['batch_size']) ? $args['batch_size'] : 50)));
  $profile = !empty($args['profile']) ? $args['profile'] : 'default';

  // Reuse the incremental pipeline: continue the active run if one exists,
  // otherwise start a new one, then process one batch now. Remaining batches
  // are handed to the self-chaining ai_async callback when available.
  // Treat 'finalizing' runs as active so a tool call mid-finalization does
  // not start a duplicate concurrent run.
  $active = ai_content_audit_active_run();
  if (!$active) {
    $finalizing = db_query(
      "SELECT * FROM {ai_content_audit_run} WHERE status = 'finalizing' ORDER BY started DESC LIMIT 1"
    )->fetchAssoc() ?: NULL;
    if ($finalizing) {
      return [
        'run_id'  => $finalizing['run_id'],
        'status'  => 'finalizing',
        'message' => 'A scan run is currently finalizing. Check audit_list_runs for status, then audit_list_clusters once complete.',
      ];
    }
  }
  if ($active) {
    $run_id = $active['run_id'];
  }
  else {
    $run_id = ai_content_audit_start_run($profile);
  }

  $result = ai_content_audit_process_batch($run_id, $batch_size);

  if (empty($result['finalized']) && module_exists('ai_async') && function_exists('ai_async_submit')) {
    ai_async_submit('ai_content_audit_async_scan_batch', [
      'run_id'     => $run_id,
      'batch_size' => $batch_size,
    ]);
    $message = "Scan started: {$result['processed']} of {$result['total']} node(s) processed; remaining batches continue in the background. Check audit_list_runs for status, then audit_list_clusters once complete.";
  }
  elseif (empty($result['finalized'])) {
    $message = "Batch processed: {$result['processed']} of {$result['total']} node(s). Call audit_trigger_scan again to continue.";
  }
  else {
    $message = 'Scan complete. Use audit_list_clusters to view results.';
  }

  $cluster_count = (int) db_query(
    'SELECT cluster_count FROM {ai_content_audit_run} WHERE run_id = :rid',
    [':rid' => $run_id]
  )->fetchField();

  return [
    'run_id' => $run_id,
    'status' => !empty($result['finalized']) ? 'complete' : 'collecting',
    'processed_nodes' => (int) $result['processed'],
    'total_nodes' => (int) $result['total'],
    'cluster_count' => $cluster_count,
    'message' => $message,
  ];
}

/**
 * Execute: propose action for a candidate.
 */
function ai_content_audit_execute_propose_action(array $args) {
  $acid = (int) (!empty($args['acid']) ? $args['acid'] : 0);
  $action = !empty($args['action']) ? $args['action'] : '';
  $reason = !empty($args['reason']) ? $args['reason'] : '';

  $allowed = ['prune', 'retire', 'flag_for_review', 'merge', 'review', 'edit_queued', 'ignored', 'dismiss'];
  if (!$acid || !in_array($action, $allowed, TRUE)) {
    return ['error' => 'acid and a valid action (' . implode(', ', $allowed) . ') are required.'];
  }

  $candidate = db_query('SELECT * FROM {ai_content_audit_candidate} WHERE acid = :acid', [':acid' => $acid])->fetchAssoc();
  if (!$candidate) {
    return ['error' => "Candidate $acid not found."];
  }
  if ($candidate['task_type'] === 'edit_proposed') {
    return ['error' => 'Review the existing draft before changing this candidate.'];
  }
  if ($candidate['is_canonical']) {
    return ['error' => "Cannot propose action on canonical node. Target a duplicate_candidate."];
  }
  if ($action === 'merge') {
    $cluster = ai_content_audit_load_cluster((int) $candidate['cluster_id']);
    if (empty($cluster['canonical_nid'])) {
      return ['error' => 'This is a related-content cluster with peer pages. Set an explicit canonical page before proposing a merge. Individual prune or review actions are still allowed.'];
    }
  }

  db_update('ai_content_audit_candidate')->fields([
    'task_type' => $action,
    'proposed_action_detail' => substr($reason, 0, 1024),
    'status' => 'pending',
    'updated' => REQUEST_TIME,
  ])->condition('acid', $acid)->execute();

  return [
    'acid' => $acid,
    'action' => $action,
    'status' => 'proposed',
    'message' => "Action '$action' proposed. Requires admin approval at admin/config/ai/content-audit/queue before execution.",
  ];
}

/**
 * Execute: classify ROT for a cluster.
 */
function ai_content_audit_execute_classify_rot(array $args) {
  $cid = (int) (!empty($args['cluster_id']) ? $args['cluster_id'] : 0);
  $rot_type = !empty($args['rot_type']) ? $args['rot_type'] : '';
  $reason = !empty($args['reason']) ? $args['reason'] : '';

  $allowed = ['redundant', 'outdated', 'trivial', 'redundant_outdated', 'review'];
  if (!$cid || !in_array($rot_type, $allowed, TRUE)) {
    return ['error' => 'cluster_id and valid rot_type required.'];
  }

  $fields = ['rot_type' => $rot_type, 'updated' => REQUEST_TIME];
  if ($reason) {
    $existing = db_query('SELECT evidence_summary FROM {ai_content_audit_cluster} WHERE cid = :cid', [':cid' => $cid])->fetchField();
    $fields['evidence_summary'] = substr('ROT: ' . $reason . ($existing ? "\n\n" . $existing : ''), 0, 2048);
  }

  db_update('ai_content_audit_cluster')->fields($fields)->condition('cid', $cid)->execute();

  return ['cluster_id' => $cid, 'rot_type' => $rot_type, 'status' => 'classified'];
}

/**
 * Execute: get node content for reading before proposing edits.
 */
function ai_content_audit_execute_get_node_content(array $args) {
  $nid = (int) (!empty($args['nid']) ? $args['nid'] : 0);
  if (!$nid) {
    return ['error' => 'nid required.'];
  }

  $node = node_load($nid);
  if (!$node || (int) $node->status !== NODE_PUBLISHED || !node_access('view', $node)) {
    return ['error' => 'The published page is no longer available.'];
  }

  $fields = ai_content_audit_collect_editable_text_fields($node);
  $paragraph_targets = ai_content_audit_collect_paragraph_text_targets($node);
  $primary_edit_target = ai_content_audit_pick_primary_edit_target($node, $fields, $paragraph_targets);
  $primary_edit_field = !empty($primary_edit_target['field_name']) ? $primary_edit_target['field_name'] : '';
  $rendered_content = ai_content_audit_extract_rendered_content($node);

  // Pull ai_content_lifecycle analysis if available.
  $lifecycle = [];
  if (module_exists('ai_content_lifecycle') && db_table_exists('content_lifecycle')) {
    $lc_row = db_query(
      'SELECT review_status, ai_results, changed FROM {content_lifecycle} WHERE entity_type = :type AND entity_id = :nid ORDER BY changed DESC LIMIT 1',
      [':type' => 'node', ':nid' => $nid]
    )->fetchAssoc();
    if ($lc_row) {
      $check = ai_content_audit_lifecycle_results([$nid]);
      $lifecycle = [
        'review_status' => $lc_row['review_status'],
        'is_current'    => (bool) $check,
        'issues'        => $check ? $check[$nid]['issues'] : [],
        'ai_analysis'   => $lc_row['ai_results'],
        'analyzed_date' => $lc_row['changed'] ? date('Y-m-d', $lc_row['changed']) : '',
      ];
    }
  }

  return [
    'nid'       => $nid,
    'vid'       => $node->vid,
    'title'     => $node->title,
    'bundle'    => $node->type,
    'status'    => (int) $node->status,
    'rendered_content' => $rendered_content,
    'primary_edit_target' => $primary_edit_target,
    'draft_unavailable_reason' => ai_content_audit_draft_unavailable_reason($node),
    'primary_edit_field' => $primary_edit_field,
    'fields'    => $fields,
    'paragraph_targets' => $paragraph_targets,
    'lifecycle' => $lifecycle,
    'edit_url'  => url('node/' . $nid . '/edit', ['absolute' => TRUE]),
  ];
}

/**
 * Execute: list pending findings from the latest completed scan.
 */
function ai_content_audit_execute_list_findings(array $args) {
  $run_id = ai_content_audit_latest_cluster_run_id();
  if (!$run_id || !db_table_exists('ai_content_audit_node_score') || !user_access('access content')) {
    return ['run_id' => NULL, 'findings' => []];
  }

  $limit = min(50, max(1, (int) ($args['limit'] ?? 10)));
  $query = db_select('ai_content_audit_node_score', 's');
  $query->innerJoin('node', 'n', 'n.nid = s.nid');
  $query->addTag('node_access');
  $query->addMetaData('base_table', 'node');
  $query->fields('s', [
    'sid', 'nid', 'title', 'bundle', 'rot_type', 'recommended_action',
    'similarity_score', 'age_months', 'node_age_months', 'composite_score', 'merge_into_nid',
    'similar_nid', 'reason',
  ]);
  $query->condition('s.run_id', $run_id);
  $query->condition('s.review_state', 'pending');
  if (!empty($args['recommended_action'])) {
    $query->condition('s.recommended_action', $args['recommended_action']);
  }
  else {
    $query->condition('s.recommended_action', 'keep', '<>');
  }
  $query->condition('n.status', NODE_PUBLISHED);
  $pending_drafts = db_select('ai_content_audit_candidate', 'c')
    ->fields('c', ['acid'])
    ->where('c.nid = s.nid')
    ->condition('c.task_type', 'edit_proposed')
    ->condition('c.status', ['pending', 'approved'], 'IN');
  $query->notExists($pending_drafts);
  $query->orderBy('s.composite_score', 'DESC')->orderBy('s.nid')->range(0, $limit);
  return ['run_id' => $run_id, 'findings' => $query->execute()->fetchAll(PDO::FETCH_ASSOC)];
}

/**
 * Returns the reason a node cannot safely receive an automated forward draft.
 */
function ai_content_audit_draft_unavailable_reason(Node $node) {
  if (!module_exists('draft_workflow') || !function_exists('_draft_workflow_type_enabled')) {
    return t('Enable Draft Workflow before proposing an AI edit.');
  }
  if (!_draft_workflow_type_enabled($node->type)) {
    return t('Enable Draft Workflow for this content type before proposing an AI edit.');
  }
  if (!draft_workflow_revision_edit_access($node)) {
    return t('The current account cannot create drafts for this page.');
  }

  $paragraphs = ai_content_audit_revision_paragraphs('node', $node);
  if ($paragraphs && !function_exists('paragraphs_host_is_active_revision')) {
    return t('The installed Paragraphs module cannot safely save inactive paragraph revisions. Queue this page for a manual edit.');
  }
  foreach ($paragraphs as $revision_id) {
    $paragraph = paragraphs_item_revision_load($revision_id);
    if (!$paragraph || ai_content_audit_revision_paragraphs('paragraphs_item', $paragraph)) {
      return t('This page contains missing or nested Paragraphs revisions. Queue it for a manual edit.');
    }
  }
  return '';
}

/**
 * Execute: stage an edit without replacing the current revision.
 */
function ai_content_audit_execute_propose_edit(array $args) {
  return ai_content_audit_save_proposed_edit($args);
}

/**
 * Save proposed changes as an inactive draft with a review item.
 *
 * @param array $args
 *   Arguments of the audit_propose_edit tool, plus an optional
 *   'target_context' for proposed_body.
 * @param string $known_text
 *   Text besides the page that may supply link addresses, such as a person's
 *   request.
 */
function ai_content_audit_save_proposed_edit(array $args, $known_text = '') {
  $acid = (int) ($args['acid'] ?? 0);
  $nid = (int) ($args['nid'] ?? 0);
  $reason = (string) ($args['reason'] ?? '');
  if (!$nid) {
    return ['error' => 'nid required.'];
  }

  $transaction = db_transaction();
  try {
    // Lock the active node row so proposals for the same page cannot race.
    $current_vid = (int) db_select('node', 'n')->fields('n', ['vid'])
      ->condition('nid', $nid)->forUpdate()->execute()->fetchField();
    $node = $current_vid ? node_load($nid, NULL, TRUE) : FALSE;
    if (!$node || (int) $node->status !== NODE_PUBLISHED || !node_access('view', $node)) {
      return ['error' => 'The published page is no longer available.'];
    }
    if (array_key_exists('expected_vid', $args) && (int) $args['expected_vid'] !== $current_vid) {
      return ['error' => 'The active revision changed. Read the page again before proposing an edit.'];
    }
    if ($error = ai_content_audit_draft_unavailable_reason($node)) {
      return ['error' => $error];
    }
    if (db_select('ai_content_audit_candidate', 'c')->condition('nid', $nid)
      ->condition('task_type', 'edit_proposed')->condition('status', ['pending', 'approved'], 'IN')
      ->countQuery()->execute()->fetchField()) {
      return ['error' => 'This page already has a pending AI draft.'];
    }

    $candidate = [];
    $score = [];
    if ($acid) {
      $candidate = db_select('ai_content_audit_candidate', 'c')->fields('c')
        ->condition('acid', $acid)->condition('nid', $nid)->forUpdate()->execute()->fetchAssoc();
      if (!$candidate || !in_array($candidate['status'], ['pending', 'edit_queued'], TRUE) || $candidate['task_type'] === 'edit_proposed') {
        return ['error' => 'A matching candidate awaiting review is required.'];
      }
    }
    else {
      $run_id = ai_content_audit_latest_cluster_run_id();
      if ($run_id && db_table_exists('ai_content_audit_node_score')) {
        $score = db_select('ai_content_audit_node_score', 's')->fields('s')
          ->condition('run_id', $run_id)->condition('nid', $nid)->condition('review_state', 'pending')
          ->forUpdate()->execute()->fetchAssoc();
      }
      if (!$score) {
        return ['error' => 'This page does not have a pending finding in the latest completed audit.'];
      }
    }

    $base_fingerprint = ai_content_audit_revision_fingerprint($node);
    $live_paragraphs = ai_content_audit_revision_paragraphs('node', $node);
    $live_paragraph_defaults = [];
    if ($live_paragraphs) {
      $live_paragraph_defaults = db_select('paragraphs_item', 'p')->fields('p', ['item_id', 'revision_id', 'archived'])
        ->condition('item_id', array_keys($live_paragraphs), 'IN')->orderBy('item_id')
        ->forUpdate()->execute()->fetchAllAssoc('item_id', PDO::FETCH_ASSOC);
    }
    $node = clone $node;
    $target_context = $args['target_context'] ?? [];
    $proposed_edits = is_array($args['proposed_edits'] ?? NULL) ? $args['proposed_edits'] : [];
    if ($proposed_edits && !empty($args['proposed_body'])) {
      return ['error' => 'Send proposed_edits or proposed_body, not both.'];
    }
    $targets = [];
    foreach (ai_content_audit_edit_targets($node) as $target) {
      $targets[ai_content_audit_target_key($target)] = $target;
    }
    $title = !empty($args['proposed_title']) ? $args['proposed_title'] : $node->title;
    $title_changed = ai_content_audit_normalize_text_for_compare($title) !== ai_content_audit_normalize_text_for_compare($node->title);
    // New values and summaries, keyed by target.
    $changes = [];
    if ($proposed_edits) {
      $edited = ai_content_audit_apply_page_edits($targets, $proposed_edits, $known_text);
      if ($edited['rejected']) {
        $key = key($edited['rejected']);
        return ['error' => 'Edit ' . ((int) $key + 1) . ' cannot be applied. ' . $edited['rejected'][$key]];
      }
      // Only the replacements are checked for unsafe markup. Filtering the
      // whole field would strip existing styles and embeds.
      foreach ($edited['values'] as $key => $value) {
        $changes[$key] = [$value, NULL];
      }
    }
    elseif (!empty($args['proposed_body']) || isset($args['proposed_summary'])) {
      if (!$target_context) {
        $target_context = !empty($args['target_field'])
          ? ['target_type' => 'node_field', 'field_name' => $args['target_field']]
          : ai_content_audit_pick_primary_edit_target($node);
      }
      // Resolve the target against the current page, not caller data.
      $key = $target_context ? ai_content_audit_target_key($target_context + ['target_type' => '', 'field_name' => '', 'item_id' => 0]) : '';
      $chosen = $targets[$key] ?? [];
      if (!$chosen || (isset($target_context['revision_id']) && (int) $target_context['revision_id'] !== (int) $chosen['revision_id'])) {
        return ['error' => 'The selected text no longer matches the active revision. Read the page again.'];
      }
      $body = !empty($args['proposed_body']) ? filter_xss_admin($args['proposed_body']) : $chosen['value'];
      $summary = isset($args['proposed_summary']) ? filter_xss_admin($args['proposed_summary']) : NULL;
      $same = 'ai_content_audit_normalize_text_for_compare';
      if ($same($body) !== $same($chosen['value']) || ($summary !== NULL && $same($summary) !== $same($chosen['summary']))) {
        // Copies of the same text change together.
        foreach ($targets as $key => $target) {
          if ($same($target['value']) === $same($chosen['value'])) {
            $changes[$key] = [$body, $summary];
          }
        }
      }
    }
    if (!$title_changed && !$changes) {
      return ['error' => 'No meaningful content change was proposed.'];
    }
    foreach ($changes as $key => $change) {
      $updated = $targets[$key]['target_type'] === 'paragraph_field'
        ? ai_content_audit_set_paragraph_target_value($node, $targets[$key], $change[0], $change[1])
        : ai_content_audit_set_text_field_value($node, $targets[$key]['field_name'], $change[0], $change[1]);
      if (!$updated) {
        return ['error' => 'The proposed text could not be written to an editable field.'];
      }
    }
    $changed_targets = array_intersect_key($targets, $changes);
    $changed_paragraphs = array_filter($changed_targets, function ($target) {
      return $target['target_type'] === 'paragraph_field';
    });
    $main_target = $changed_paragraphs ? reset($changed_paragraphs) : (reset($changed_targets) ?: ai_content_audit_pick_primary_edit_target($node));
    $target_field = $main_target['field_name'] ?? '';
    $paragraph_item_id = $changed_paragraphs ? $main_target['item_id'] : 0;
    $paragraph_previous_revision_id = $changed_paragraphs ? $main_target['revision_id'] : 0;
    $node->title = backdrop_substr($title, 0, 255);

    if (!$acid) {
      $acid = ai_content_audit_queue_rot_candidate($score);
      if (!$acid) {
        return ['error' => 'This page is already awaiting an editorial action.'];
      }
    }
    $node->revision = TRUE;
    $node->is_new_revision = TRUE;
    $node->is_active_revision = FALSE;
    $node->log = 'AI proposed edit: ' . backdrop_substr($reason, 0, 255);
    // The URL alias belongs to the published page. A draft title must not change
    // it before approval.
    unset($node->path);
    node_save($node);
    $proposed_vid = (int) $node->vid;
    $active_vid = (int) db_select('node', 'n')->fields('n', ['vid'])
      ->condition('nid', $nid)->execute()->fetchField();
    if ($proposed_vid === $current_vid || $active_vid !== $current_vid) {
      throw new RuntimeException('The proposed revision did not remain inactive.');
    }

    $paragraph_proposed_revision_id = 0;
    if ($live_paragraphs) {
      $current_defaults = db_select('paragraphs_item', 'p')->fields('p', ['item_id', 'revision_id', 'archived'])
        ->condition('item_id', array_keys($live_paragraphs), 'IN')->orderBy('item_id')
        ->execute()->fetchAllAssoc('item_id', PDO::FETCH_ASSOC);
      if ($live_paragraph_defaults !== $current_defaults) {
        throw new RuntimeException('Saving the draft changed a live paragraph revision.');
      }
      $draft_paragraphs = ai_content_audit_revision_paragraphs('node', $node);
      foreach ($changed_paragraphs as $target) {
        $draft_revision_id = $draft_paragraphs[$target['item_id']] ?? 0;
        if (!$draft_revision_id || $draft_revision_id === (int) $target['revision_id']) {
          throw new RuntimeException('The draft did not save a separate paragraph revision.');
        }
      }
      $paragraph_proposed_revision_id = $draft_paragraphs[$paragraph_item_id] ?? 0;
    }
    unset($main_target['value'], $main_target['summary']);
    db_update('ai_content_audit_candidate')->fields([
      'task_type' => 'edit_proposed',
      'before_state' => json_encode([
        'current_vid' => $current_vid,
        'base_fingerprint' => $base_fingerprint,
        'proposed_vid' => $proposed_vid,
        'target_field' => $target_field,
        'target_context' => $main_target,
        'paragraph_item_id' => $paragraph_item_id,
        'paragraph_previous_revision_id' => $paragraph_previous_revision_id,
        'paragraph_proposed_revision_id' => $paragraph_proposed_revision_id,
        'original_task_type' => $candidate['task_type'] ?? 'edit_queued',
        'original_status' => $candidate['status'] ?? 'edit_queued',
      ], JSON_THROW_ON_ERROR),
      'proposed_action_detail' => backdrop_substr($reason, 0, 8000),
      'status' => 'pending',
      'error_message' => NULL,
      'updated' => REQUEST_TIME,
    ])->condition('acid', $acid)->execute();
    if (db_table_exists('ai_content_audit_node_score')) {
      db_update('ai_content_audit_node_score')->fields(['review_state' => 'actioned', 'updated' => REQUEST_TIME])
        ->condition('run_id', $score['run_id'] ?? $candidate['run_id'])
        ->condition('nid', $nid)->condition('review_state', 'pending')->execute();
    }
  }
  catch (Throwable $e) {
    $transaction->rollback();
    entity_get_controller('node')->resetCache([$nid]);
    watchdog_exception('ai_content_audit', $e);
    return ['error' => 'Could not save an inactive draft and its review item. Check the site log.'];
  }

  return [
    'acid' => $acid,
    'nid' => $nid,
    'current_vid' => $current_vid,
    'proposed_vid' => $proposed_vid,
    'review_url' => url('node/' . $nid . '/revisions/' . $proposed_vid . '/edit_revision', ['absolute' => TRUE]),
    'revisions_url' => url('node/' . $nid . '/revisions', ['absolute' => TRUE]),
    'diff_url' => url('admin/config/ai/content-audit/proposed-edit/' . $acid . '/diff', ['absolute' => TRUE]),
    'message' => 'Draft saved. Review, edit, or reject it from the Content Audit Action Queue.',
  ];
}

// Field-level helpers (text-field readers/writers, paragraph target picking,
// normalize_text_for_compare) live in ai_content_audit.fields.inc.

/**
 * Extract rendered main content from a node using the shared AI extractor.
 */
function ai_content_audit_extract_rendered_content($node) {
  require_once backdrop_get_path('module', 'ai') . '/includes/AIContentExtractor.php';
  return AIContentExtractor::extractEntityText('node', $node, [
    'view_mode' => 'full',
    'include_label' => FALSE,
  ]);
}

/**
 * Execute: dismiss cluster.
 */
function ai_content_audit_execute_dismiss_cluster(array $args) {
  $cid = (int) (!empty($args['cluster_id']) ? $args['cluster_id'] : 0);
  if (!$cid) {
    return ['error' => 'cluster_id required.'];
  }
  $reason = !empty($args['reason']) ? $args['reason'] : '';

  db_update('ai_content_audit_cluster')->fields([
    'review_state' => 'dismissed',
    'evidence_summary' => substr($reason, 0, 2048),
    'updated' => REQUEST_TIME,
  ])->condition('cid', $cid)->execute();

  return ['cluster_id' => $cid, 'status' => 'dismissed', 'message' => "Cluster $cid dismissed."];
}
