<?php

/**
 * @file
 * Apply approved candidate actions (prune, merge, edit_proposed, flag).
 *
 * Extracted from ai_content_audit.scanner.inc. Loaded on demand by
 * ai_content_audit_apply_approved() in the .module file. Pure execution —
 * no scanning, clustering, scoring, or LLM calls here.
 */

/**
 * Execute approved candidate actions. Returns count applied.
 */
function ai_content_audit_execute_approved($limit = 5, array $acids = []) {
  $query = db_select('ai_content_audit_candidate', 'ca');
  $query->fields('ca');
  $query->condition('status', 'approved');
  if ($acids) {
    $query->condition('acid', $acids, 'IN');
  }
  $query->orderBy('approved_at', 'ASC');
  $query->range(0, (int) $limit);
  $candidates = $query->execute()->fetchAllAssoc('acid', PDO::FETCH_ASSOC);

  $applied = 0;
  foreach ($candidates as $candidate) {
    $transaction = db_transaction();
    try {
      // Lock in the same order as proposal creation.
      db_select('node', 'n')->fields('n', ['vid'])
        ->condition('nid', $candidate['nid'])->forUpdate()->execute()->fetchField();
      $candidate = db_select('ai_content_audit_candidate', 'c')->fields('c')
        ->condition('acid', $candidate['acid'])->condition('status', 'approved')
        ->forUpdate()->execute()->fetchAssoc();
      if (!$candidate) {
        continue;
      }

      $success = ai_content_audit_apply_candidate($candidate);
      if ($success === NULL) {
        // Leave actions awaiting a reviewer who can activate the revision.
        continue;
      }
      $fields = ['status' => $success ? 'applied' : 'failed', 'updated' => REQUEST_TIME];
      if ($success) {
        $fields += ['applied_at' => REQUEST_TIME, 'error_message' => NULL];
      }
      db_update('ai_content_audit_candidate')->fields($fields)->condition('acid', $candidate['acid'])->execute();
      if ($success) {
        $applied++;
      }
    }
    catch (Throwable $e) {
      $transaction->rollback();
      watchdog_exception('ai_content_audit', $e);
    }
    finally {
      unset($transaction);
    }
  }

  return $applied;
}

/**
 * Apply a single approved candidate action.
 */
function ai_content_audit_apply_candidate(array $candidate) {
  $nid = (int) $candidate['nid'];
  $task_type = $candidate['task_type'];

  if (!$nid || $task_type === 'canonical') {
    return FALSE;
  }

  $node = node_load($nid, NULL, TRUE);
  if (!$node) {
    db_update('ai_content_audit_candidate')->fields([
      'error_message' => "Node $nid not found.",
    ])->condition('acid', $candidate['acid'])->execute();
    return FALSE;
  }

  $transaction = db_transaction();
  try {
    switch ($task_type) {
      case 'edit_proposed':
        $state = !empty($candidate['before_state']) ? json_decode($candidate['before_state'], TRUE) : [];
        $base_vid = (int) ($state['current_vid'] ?? 0);
        $proposed_vid = (int) ($state['proposed_vid'] ?? 0);
        if (!$base_vid || !$proposed_vid || $base_vid === $proposed_vid) {
          throw new RuntimeException('The proposal is missing its original or draft revision.');
        }
        if ((int) $node->vid === $proposed_vid) {
          // An authorized reviewer already activated this exact revision.
          return TRUE;
        }
        module_load_include('inc', 'ai_content_audit', 'includes/ai_content_audit.fields');
        if ((int) $node->vid !== $base_vid || (!empty($state['base_fingerprint']) && $state['base_fingerprint'] !== ai_content_audit_revision_fingerprint($node))) {
          throw new RuntimeException('The active revision changed after this draft was created. Review the latest revision before proposing another edit.');
        }
        if (!module_exists('draft_workflow') || !_draft_workflow_type_enabled($node->type)) {
          throw new RuntimeException('Enable Draft Workflow for this content type before applying a draft.');
        }
        if (!draft_workflow_activate_access($node)) {
          db_update('ai_content_audit_candidate')->fields([
            'error_message' => 'This draft needs a reviewer with Draft Workflow activation access.',
          ])->condition('acid', $candidate['acid'])->execute();
          return NULL;
        }
        $proposed = node_load($nid, $proposed_vid, TRUE);
        if (!$proposed || (int) $proposed->nid !== $nid) {
          throw new RuntimeException('The proposed revision no longer exists.');
        }
        $proposed->status = $node->status;
        $proposed->setIsActiveRevision();
        $proposed->save();
        if ((int) db_select('node', 'n')->fields('n', ['vid'])->condition('nid', $nid)->execute()->fetchField() !== $proposed_vid) {
          throw new RuntimeException('Draft Workflow did not activate the proposed revision.');
        }
        return TRUE;

      case 'duplicate_candidate':
      case 'prune':
      case 'retire':
        $node->status = 0;
        node_save($node);
        return TRUE;

      case 'flag_for_review':
      case 'refresh':
      case 'merge':
      case 'review':
        if (module_exists('ai_content_lifecycle') && db_table_exists('content_lifecycle')) {
          $existing = db_query(
            'SELECT id FROM {content_lifecycle} WHERE entity_type = :type AND entity_id = :id LIMIT 1',
            [':type' => 'node', ':id' => $nid]
          )->fetchField();
          if ($existing) {
            db_update('content_lifecycle')->fields([
              'review_status' => 'needs_review',
              'changed'       => REQUEST_TIME,
            ])->condition('id', $existing)->execute();
          }
          else {
            $lifecycle = entity_create('content_lifecycle', [
              'entity_type'   => 'node',
              'entity_bundle' => $node->type,
              'entity_id'     => $nid,
              'label'         => $node->title,
              'review_status' => 'needs_review',
            ]);
            entity_save('content_lifecycle', $lifecycle);
          }
        }
        return TRUE;

      default:
        return FALSE;
    }
  }
  catch (Throwable $e) {
    $transaction->rollback();
    entity_get_controller('node')->resetCache([$nid]);
    db_update('ai_content_audit_candidate')->fields([
      'error_message' => substr($e->getMessage(), 0, 512),
    ])->condition('acid', $candidate['acid'])->execute();
    return FALSE;
  }
}
