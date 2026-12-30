<?php

/**
 * @file
 * Cluster scoring and ROT classification.
 *
 * Extracted from ai_content_audit.scanner.inc. Pure functions over already-
 * built clusters: pick canonical, age score, traffic score, composite rank,
 * ROT classification, recommended action. No clustering or LLM here.
 */

module_load_include('inc', 'ai_content_audit', 'includes/ai_content_audit.fields');

/**
 * Similarity required before a related-content cluster becomes actionable.
 *
 * The scan threshold is intentionally lower so editors can discover related
 * pages. Action recommendations need stronger evidence than discovery alone.
 */
define('AI_CONTENT_AUDIT_ACTIONABLE_SIMILARITY_THRESHOLD', 0.85);

/**
 * Similarity required before an action can recommend pruning.
 */
define('AI_CONTENT_AUDIT_PRUNE_SIMILARITY_THRESHOLD', 0.90);

/**
 * Minimum creation age for a conservative legacy-content retire suggestion.
 */
define('AI_CONTENT_AUDIT_RETIRE_MIN_NODE_AGE_MONTHS', 120);

/**
 * Maximum normalized traffic score considered low enough for retirement.
 */
define('AI_CONTENT_AUDIT_RETIRE_MAX_TRAFFIC_SCORE', 0.05);

/**
 * Pick canonical node using multi-factor evaluation: traffic, length, and recency.
 *
 * Rather than selecting whatever duplicate happened to have a minor typo fixed
 * yesterday, this evaluates:
 * - Traffic (GA4 views): The page users visit and search engines index.
 * - Content substantiveness: Length/word count of the body (comprehensive page
 *   preferred over a stub).
 * - Recency & authority: Established creation and recent updates.
 *
 * @param array $node_rows
 *   Array of node rows keyed by nid (containing changed, created, title, type).
 * @param array $traffic_by_nid
 *   Optional preloaded traffic counts by nid.
 * @param array $length_by_nid
 *   Optional preloaded body lengths by nid.
 *
 * @return int
 *   The selected canonical NID.
 */
function ai_content_audit_pick_canonical(array $node_rows, array $traffic_by_nid = [], array $length_by_nid = []) {
  if (empty($node_rows)) {
    return 0;
  }
  if (count($node_rows) === 1) {
    return (int) key($node_rows);
  }

  $nids = array_keys($node_rows);

  // 1. Preload traffic if not provided.
  if (empty($traffic_by_nid) && db_table_exists('ai_content_audit_traffic')) {
    $traffic_count = db_query('SELECT COUNT(*) FROM {ai_content_audit_traffic}')->fetchField();
    if ($traffic_count) {
      $sources = array_map(function($nid) { return 'node/' . $nid; }, $nids);
      $aliases = db_query(
        'SELECT source, alias FROM {url_alias} WHERE source IN (:sources)',
        [':sources' => $sources]
      )->fetchAllKeyed();

      $nid_paths = [];
      foreach ($nids as $nid) {
        $nid_paths[$nid] = ['/node/' . $nid];
        $src = 'node/' . $nid;
        if (!empty($aliases[$src])) {
          $nid_paths[$nid][] = '/' . ltrim($aliases[$src], '/');
        }
      }
      $all_paths = array_values(array_unique(array_merge(...array_values($nid_paths))));
      $traffic_rows = db_query(
        'SELECT path, pageviews FROM {ai_content_audit_traffic} WHERE path IN (:paths)',
        [':paths' => $all_paths]
      )->fetchAllKeyed();

      foreach ($nids as $nid) {
        $views = 0;
        foreach ($nid_paths[$nid] as $path) {
          if (!empty($traffic_rows[$path])) {
            $views = max($views, (int) $traffic_rows[$path]);
          }
        }
        $traffic_by_nid[$nid] = $views;
      }
    }
  }

  // 2. Preload editable text lengths. This includes paragraph-backed content,
  // which is common for article bundles on this site.
  if (empty($length_by_nid)) {
    foreach ($nids as $nid) {
      $length_by_nid[$nid] = ai_content_audit_get_node_audit_text_length($nid);
    }
  }

  $max_traffic = !empty($traffic_by_nid) ? max($traffic_by_nid) : 0;
  $max_length = !empty($length_by_nid) ? max($length_by_nid) : 0;

  $min_changed = PHP_INT_MAX;
  $max_changed = 0;
  foreach ($node_rows as $row) {
    $c = (int) ($row['changed'] ?? 0);
    if ($c > 0) {
      $min_changed = min($min_changed, $c);
      $max_changed = max($max_changed, $c);
    }
  }
  $changed_range = max(1, $max_changed - $min_changed);

  $best = NULL;
  $best_score = -1.0;

  foreach ($node_rows as $nid => $row) {
    $traffic = (int) ($traffic_by_nid[$nid] ?? 0);
    $length = (int) ($length_by_nid[$nid] ?? 0);
    $changed = (int) ($row['changed'] ?? 0);

    $traffic_norm = ($max_traffic > 0) ? ($traffic / $max_traffic) : 0.0;
    $length_norm = ($max_length > 0) ? ($length / $max_length) : 0.0;
    $changed_norm = ($max_changed > $min_changed) ? (($changed - $min_changed) / $changed_range) : 0.5;

    // Weight allocation:
    // If traffic data exists across the cluster, it's a dominant signal (50%).
    // Content length prevents stubs from winning (35%).
    // Recency provides tie-breaking (15%).
    if ($max_traffic > 0) {
      $score = ($traffic_norm * 0.50) + ($length_norm * 0.35) + ($changed_norm * 0.15);
    }
    else {
      // Without traffic, substantiveness (65%) and recency/authority (35%) decide.
      $score = ($length_norm * 0.65) + ($changed_norm * 0.35);
    }

    if ($score > $best_score) {
      $best_score = $score;
      $best = $nid;
    }
    elseif (abs($score - $best_score) < 0.0001) {
      // Tie breaker: prefer most recently updated.
      if ($changed > (int) ($node_rows[$best]['changed'] ?? 0)) {
        $best = $nid;
      }
    }
  }

  return $best ? (int) $best : (int) key($node_rows);
}

/**
 * Calculate smooth age score for a single timestamp.
 *
 * 0.0 = fresh (below decay start), 1.0 = fully stale (above stale threshold).
 * Scales linearly between decay_start_months and stale_age_months.
 *
 * @param int $changed
 *   Unix timestamp of node changed time.
 * @param int|null $stale_age_months
 *   Months to reach 1.0 staleness (default 24).
 * @param int|null $decay_start_months
 *   Months before decay begins (default 6).
 *
 * @return float
 *   Score between 0.0 and 1.0.
 */
function ai_content_audit_node_age_score($changed, $stale_age_months = NULL, $decay_start_months = NULL) {
  $changed = (int) $changed;
  if (!$changed) {
    return 0.0;
  }

  if ($stale_age_months === NULL || $decay_start_months === NULL) {
    $config = config('ai_content_audit.settings');
    if ($stale_age_months === NULL) {
      $stale_age_months = (int) ($config->get('stale_age_months') ?: 24);
    }
    if ($decay_start_months === NULL) {
      $decay_start_months = (int) ($config->get('decay_start_months') ?: 6);
    }
  }

  $age_seconds = REQUEST_TIME - $changed;
  $min_seconds = max(0, $decay_start_months) * 30 * 86400;
  $max_seconds = max($decay_start_months + 1, $stale_age_months) * 30 * 86400;

  if ($age_seconds <= $min_seconds) {
    return 0.0;
  }
  if ($age_seconds >= $max_seconds) {
    return 1.0;
  }

  $score = ($age_seconds - $min_seconds) / ($max_seconds - $min_seconds);
  return round(min(1.0, max(0.0, $score)), 4);
}

/**
 * Score cluster age as the average smooth decay of all member nodes.
 *
 * 0.0 = all fresh, 1.0 = all stale.
 */
function ai_content_audit_age_score(array $node_rows, $stale_age_months = NULL, $decay_start_months = NULL) {
  if (empty($node_rows)) {
    return 0.0;
  }
  $scores = [];
  foreach ($node_rows as $row) {
    $changed = isset($row['changed']) ? (int) $row['changed'] : 0;
    $scores[] = ai_content_audit_node_age_score($changed, $stale_age_months, $decay_start_months);
  }
  return round(array_sum($scores) / count($scores), 4);
}

/**
 * Calculate the actual age of a node in 30-day months.
 *
 * This is a display/reporting value. Unlike age_score, it is not flattened to
 * 0 or 1 by freshness and staleness thresholds.
 */
function ai_content_audit_node_age_months($changed) {
  $changed = (int) $changed;
  if (!$changed || REQUEST_TIME <= $changed) {
    return 0.0;
  }

  return round((REQUEST_TIME - $changed) / (30 * 86400), 2);
}

/**
 * Calculate a node's actual age from its creation timestamp.
 *
 * This intentionally differs from ai_content_audit_node_age_months(), which
 * measures time since the last change for freshness/staleness context.
 */
function ai_content_audit_node_created_age_months($created) {
  $created = (int) $created;
  if (!$created || REQUEST_TIME <= $created) {
    return 0.0;
  }

  return round((REQUEST_TIME - $created) / (30 * 86400), 2);
}

/**
 * Classify a cluster using the ROT framework.
 *
 * - Redundant: near-identical content, both relatively recent.
 * - Outdated: strong overlap with stale members, or a later lifecycle signal.
 * - Trivial: loosely related, low composite priority.
 *
 * Related-content discovery below the actionable similarity threshold returns
 * 'review' regardless of age. This prevents old but distinct articles from
 * being labeled as refresh work.
 *
 * Returns a string: 'redundant', 'outdated', 'trivial',
 * 'redundant_outdated', or 'review'.
 */
function ai_content_audit_rot_classify($similarity_score, $age_score, $composite_score = 0.0) {
  $is_similar = $similarity_score >= AI_CONTENT_AUDIT_ACTIONABLE_SIMILARITY_THRESHOLD;
  $is_old     = $age_score >= 0.5;
  $is_trivial = $composite_score < 0.35 && !$is_similar;

  if ($is_trivial) {
    return 'trivial';
  }
  // A merely related and old cluster is still a review item. Age alone must
  // not turn distinct articles into refresh or consolidation work.
  if (!$is_similar) {
    return 'review';
  }
  if ($is_old) {
    return 'redundant_outdated';
  }
  return 'redundant';
}

/**
 * Derive recommended action from ROT classification.
 */
function ai_content_audit_recommend_action($similarity_score, $age_score, $composite_score = 0.0) {
  $rot = ai_content_audit_rot_classify($similarity_score, $age_score, $composite_score);
  switch ($rot) {
    case 'redundant':
      return $similarity_score >= AI_CONTENT_AUDIT_PRUNE_SIMILARITY_THRESHOLD ? 'prune' : 'merge';
    case 'redundant_outdated':
      return $similarity_score >= AI_CONTENT_AUDIT_PRUNE_SIMILARITY_THRESHOLD ? 'prune' : 'merge';
    case 'outdated':
      return 'refresh';
    case 'trivial':
      return 'review';
    default:
      return 'review';
  }
}

/**
 * Score clusters by traffic using the stored GA4 data.
 */
function ai_content_audit_score_traffic($run_id) {
  if (!db_table_exists('ai_content_audit_traffic')) {
    return;
  }
  $traffic_count = db_query('SELECT COUNT(*) FROM {ai_content_audit_traffic}')->fetchField();
  if (!$traffic_count) {
    return;
  }

  $cluster_ids = db_query(
    'SELECT cid FROM {ai_content_audit_cluster} WHERE run_id = :rid',
    [':rid' => $run_id]
  )->fetchCol();
  if (empty($cluster_ids)) {
    return;
  }

  $candidates = db_query(
    'SELECT cluster_id, nid FROM {ai_content_audit_candidate} WHERE cluster_id IN (:cids)',
    [':cids' => $cluster_ids]
  )->fetchAll(PDO::FETCH_ASSOC);
  if (empty($candidates)) {
    return;
  }

  $nids = array_values(array_unique(array_column($candidates, 'nid')));
  $sources = array_map(function($nid) { return 'node/' . $nid; }, $nids);
  $aliases = db_query(
    'SELECT source, alias FROM {url_alias} WHERE source IN (:sources)',
    [':sources' => $sources]
  )->fetchAllKeyed();

  $nid_paths = [];
  foreach ($nids as $nid) {
    $nid_paths[$nid] = ['/node/' . $nid];
    $src = 'node/' . $nid;
    if (!empty($aliases[$src])) {
      $nid_paths[$nid][] = '/' . ltrim($aliases[$src], '/');
    }
  }

  $all_paths = array_values(array_unique(array_merge(...array_values($nid_paths))));
  $traffic = db_query(
    'SELECT path, pageviews FROM {ai_content_audit_traffic} WHERE path IN (:paths)',
    [':paths' => $all_paths]
  )->fetchAllKeyed();

  $nid_views = [];
  foreach ($nids as $nid) {
    $views = 0;
    foreach ($nid_paths[$nid] as $path) {
      if (!empty($traffic[$path])) {
        $views = max($views, (int) $traffic[$path]);
      }
    }
    $nid_views[$nid] = $views;
  }

  $cluster_buckets = [];
  foreach ($candidates as $row) {
    $cluster_buckets[$row['cluster_id']][] = $nid_views[$row['nid']] ?? 0;
  }
  $cluster_avg = [];
  foreach ($cluster_buckets as $cid => $views_list) {
    $cluster_avg[$cid] = array_sum($views_list) / count($views_list);
  }

  $max = max($cluster_avg);
  if ($max <= 0) {
    return;
  }

  foreach ($cluster_avg as $cid => $avg) {
    db_update('ai_content_audit_cluster')
      ->fields(['traffic_score' => round($avg / $max, 4)])
      ->condition('cid', $cid)
      ->execute();
  }
}

/**
 * Retrieve normalized weights for similarity, age, and traffic.
 *
 * If GA4 traffic data is missing, the weights automatically re-normalize
 * across similarity and age so the maximum consolidation priority remains 1.0.
 *
 * @param bool|null $has_traffic
 *   Whether traffic data is present. If NULL, auto-detected from DB.
 *
 * @return array
 *   Associative array with keys 'similarity', 'age', 'traffic', and 'raw'.
 */
function ai_content_audit_get_priority_weights($has_traffic = NULL) {
  $config = config('ai_content_audit.settings');
  $w_sim = max(0, (float) ($config->get('weight_similarity') ?? 50));
  $w_age = max(0, (float) ($config->get('weight_age') ?? 30));
  $w_traf = max(0, (float) ($config->get('weight_traffic') ?? 20));

  if ($has_traffic === NULL) {
    $has_traffic = FALSE;
    if (db_table_exists('ai_content_audit_traffic')) {
      $has_traffic = (bool) db_query('SELECT COUNT(*) FROM {ai_content_audit_traffic}')->fetchField();
    }
  }

  if (!$has_traffic) {
    $sum = $w_sim + $w_age;
    $norm_sim = $sum > 0 ? ($w_sim / $sum) : 0.625;
    $norm_age = $sum > 0 ? ($w_age / $sum) : 0.375;
    $norm_traf = 0.0;
  }
  else {
    $sum = $w_sim + $w_age + $w_traf;
    $norm_sim = $sum > 0 ? ($w_sim / $sum) : 0.50;
    $norm_age = $sum > 0 ? ($w_age / $sum) : 0.30;
    $norm_traf = $sum > 0 ? ($w_traf / $sum) : 0.20;
  }

  return [
    'similarity' => $norm_sim,
    'age' => $norm_age,
    'traffic' => $norm_traf,
    'raw' => [
      'similarity' => $w_sim,
      'age' => $w_age,
      'traffic' => $w_traf,
    ],
    'has_traffic' => (bool) $has_traffic,
  ];
}

/**
 * Store a ROT assessment for every node in a scan.
 *
 * $similarity maps each nid to the 'score' and 'nid' of its closest page.
 * $merge_into maps near-duplicate nids a decision model confirmed as
 * interchangeable to the page they should merge into. Exact duplicates come
 * from the run's stored clusters.
 */
function ai_content_audit_store_node_scores($run_id, array $nodes, array $similarity = [], array $merge_into = []) {
  if (empty($nodes)) {
    return 0;
  }

  db_delete('ai_content_audit_node_score')->condition('run_id', $run_id)->execute();

  $nids = array_keys($nodes);
  $views = ai_content_audit_get_node_pageviews($nids);
  $max_views = !empty($views) ? max($views) : 0;
  $decisions = ai_content_audit_previous_decisions($nodes);

  $rows = [];
  foreach ($nodes as $nid => $node) {
    $nid = (int) $nid;
    $rows[$nid] = [
      'run_id' => $run_id,
      'nid' => $nid,
      'title' => substr($node['title'], 0, 512),
      'bundle' => substr($node['bundle'], 0, 128),
      'similarity_score' => max(0.0, min(1.0, (float) ($similarity[$nid]['score'] ?? 0.0))),
      'similar_nid' => (int) ($similarity[$nid]['nid'] ?? 0),
      'merge_into_nid' => (int) ($merge_into[$nid] ?? 0),
      'age_months' => ai_content_audit_node_age_months($node['changed']),
      'node_age_months' => ai_content_audit_node_created_age_months($node['created']),
      'age_score' => ai_content_audit_node_age_score($node['changed']),
      'traffic_score' => $max_views > 0 ? round(($views[$nid] ?? 0) / $max_views, 4) : 0.0,
      'review_state' => $decisions[$nid]['review_state'] ?? 'pending',
      'created' => REQUEST_TIME,
      'updated' => $decisions[$nid]['updated'] ?? REQUEST_TIME,
    ];
  }

  foreach (ai_content_audit_assess_scores($run_id, $rows) as $row) {
    db_insert('ai_content_audit_node_score')->fields($row)->execute();
  }
  return count($rows);
}

/**
 * Find review decisions that still apply to unchanged pages.
 *
 * "Ignore" lasts until the page is edited. "Actioned" also needs an open item
 * in the Action Queue, so a rejected or finished action returns the page to
 * review.
 *
 * @param array $nodes
 *   Inventory rows keyed by nid.
 *
 * @return array
 *   Arrays with 'review_state' and 'updated', keyed by nid.
 */
function ai_content_audit_previous_decisions(array $nodes) {
  $rows = db_query(
    "SELECT s.nid, s.review_state, s.updated FROM {ai_content_audit_node_score} s
      INNER JOIN (SELECT MAX(sid) AS sid FROM {ai_content_audit_node_score} GROUP BY nid) latest ON latest.sid = s.sid
      WHERE s.review_state IN ('dismissed', 'actioned')"
  )->fetchAll(PDO::FETCH_ASSOC);
  if (!$rows) {
    return [];
  }

  $open = db_query(
    "SELECT DISTINCT nid FROM {ai_content_audit_candidate}
      WHERE status IN ('approved', 'edit_queued')
        OR (status = 'pending' AND task_type NOT IN ('canonical', 'duplicate_candidate', 'related'))"
  )->fetchCol();
  $open = array_fill_keys(array_map('intval', $open), TRUE);

  $decisions = [];
  foreach ($rows as $row) {
    $nid = (int) $row['nid'];
    if (!isset($nodes[$nid]) || (int) $nodes[$nid]['changed'] > (int) $row['updated']) {
      continue;
    }
    if ($row['review_state'] === 'actioned' && !isset($open[$nid])) {
      continue;
    }
    $decisions[$nid] = [
      'review_state' => $row['review_state'],
      'updated' => (int) $row['updated'],
    ];
  }
  return $decisions;
}

/**
 * Add the classification, recommendation, reason and priority to score rows.
 *
 * @param string $run_id
 *   The run the rows belong to; its clusters identify exact duplicates.
 * @param array $rows
 *   Score rows keyed by nid.
 *
 * @return array
 *   The rows with 'rot_type', 'recommended_action', 'reason' and
 *   'composite_score' set.
 */
function ai_content_audit_assess_scores($run_id, array $rows) {
  if (!$rows) {
    return [];
  }
  $nids = array_keys($rows);
  $views = ai_content_audit_get_node_pageviews($nids);
  $weights = ai_content_audit_get_priority_weights();
  $checks = ai_content_audit_lifecycle_results($nids);
  $canonical = db_query(
    'SELECT ca.nid, c.canonical_nid FROM {ai_content_audit_candidate} ca
      INNER JOIN {ai_content_audit_cluster} c ON c.cid = ca.cluster_id
      WHERE ca.run_id = :rid AND ca.nid IN (:nids) AND c.canonical_nid > 0',
    [':rid' => $run_id, ':nids' => $nids]
  )->fetchAllKeyed();

  $related = $canonical;
  foreach ($rows as $row) {
    $related[] = $row['similar_nid'];
    $related[] = $row['merge_into_nid'];
  }
  $related = array_values(array_unique(array_filter(array_map('intval', $related))));
  $titles = $related
    ? db_query('SELECT nid, title FROM {node} WHERE nid IN (:nids)', [':nids' => $related])->fetchAllKeyed()
    : [];

  foreach ($rows as $nid => $row) {
    $canonical_nid = (int) ($canonical[$nid] ?? 0);
    if ($canonical_nid) {
      $row['similarity_score'] = 1.0;
      if ($canonical_nid !== (int) $nid) {
        $row['similar_nid'] = $canonical_nid;
      }
    }
    $rows[$nid] = array_merge($row, ai_content_audit_assess_page($row, [
      'canonical_nid' => $canonical_nid,
      'check' => $checks[$nid] ?? NULL,
      'traffic_known' => isset($views[$nid]),
      'content_length' => ai_content_audit_get_node_audit_text_length($nid),
      'titles' => $titles,
      'weights' => $weights,
    ]));
  }
  return $rows;
}

/**
 * Assess one page from its evidence.
 *
 * The first matching rule wins. Age or similarity alone never recommends a
 * change: they lead to a review.
 *
 * @param array $row
 *   A score row with its similarity, age and traffic values.
 * @param array $evidence
 *   - canonical_nid: the kept page of this page's exact duplicate set, or 0.
 *   - check: the current content check, with 'issues' and 'open', or NULL.
 *   - traffic_known: whether the traffic import covers this page.
 *   - content_length: length of the page text.
 *   - titles: titles of related pages, keyed by nid.
 *   - weights: priority weights.
 *
 * @return array
 *   'rot_type', 'recommended_action', 'reason' and 'composite_score'.
 */
function ai_content_audit_assess_page(array $row, array $evidence) {
  $canonical_nid = (int) $evidence['canonical_nid'];
  $check = $evidence['check'];
  $issues = $check && $check['open'] ? $check['issues'] : [];
  $title = function ($nid) use ($evidence) {
    return '"' . ($evidence['titles'][$nid] ?? t('Unknown page')) . '" (#' . (int) $nid . ')';
  };

  $similarity = (float) $row['similarity_score'];
  $age = (float) $row['age_score'];
  $is_similar = $similarity >= AI_CONTENT_AUDIT_ACTIONABLE_SIMILARITY_THRESHOLD;
  $is_old = $age >= 0.5;
  $redundant = $is_old ? 'redundant_outdated' : 'redundant';
  $can_retire = $age >= 1.0
    && (float) $row['node_age_months'] >= AI_CONTENT_AUDIT_RETIRE_MIN_NODE_AGE_MONTHS
    && !empty($evidence['traffic_known'])
    && (float) $row['traffic_score'] <= AI_CONTENT_AUDIT_RETIRE_MAX_TRAFFIC_SCORE;

  if ($canonical_nid && $canonical_nid !== (int) $row['nid']) {
    $result = [$redundant, 'prune', t('Exact copy of !page.', ['!page' => $title($canonical_nid)])];
  }
  elseif ($row['merge_into_nid']) {
    $result = [$redundant, 'merge', t('Covers the same subject as !page.', ['!page' => $title($row['merge_into_nid'])])];
  }
  elseif ($can_retire) {
    $result = ['outdated', 'retire', t('Created over 10 years ago, not updated recently, and rarely visited.')];
  }
  elseif ($issues) {
    $result = ['outdated', 'refresh', ai_content_audit_issues_reason($issues)];
  }
  elseif ($canonical_nid) {
    $result = [$redundant, 'keep', t('Recommended page to keep from a set of exact copies.')];
  }
  elseif ($is_similar) {
    $result = [$redundant, 'review', $row['similar_nid']
      ? t('Very similar to !page. Compare them before changing either.', ['!page' => $title($row['similar_nid'])])
      : t('Very similar to another page. The next scan will show which one.')];
  }
  elseif ($is_old) {
    // A clean check does not clear an old page. A person decides to keep it.
    $months = ['!count' => (int) round($row['age_months'])];
    $result = ['outdated', 'review', $check
      ? t('Not updated in !count months. The content check found nothing that needs attention.', $months)
      : t('Not updated in !count months. Its content has not been checked.', $months)];
  }
  elseif ((int) $evidence['content_length'] < 300) {
    $result = ['trivial', 'review', t('Very little text.')];
  }
  elseif ($check) {
    $result = ['current', 'keep', t('The content check found nothing that needs attention.')];
  }
  else {
    $result = ['review', 'review', t('The content has not been checked.')];
  }

  $weights = $evidence['weights'];
  $priority = $similarity * $weights['similarity'] + $age * $weights['age'] + (float) $row['traffic_score'] * $weights['traffic'];
  // Confirmed problems count for half of the priority once a page is checked.
  if ($check) {
    $severity = ['high' => 1.0, 'medium' => 0.6, 'low' => 0.2];
    $worst = 0.0;
    foreach ($issues as $issue) {
      $worst = max($worst, $severity[$issue['severity']] ?? 0.0);
    }
    $priority = 0.5 * $worst + 0.5 * $priority;
  }

  return [
    'rot_type' => $result[0],
    'recommended_action' => $result[1],
    'reason' => $result[2],
    'composite_score' => round($priority, 4),
  ];
}

/**
 * Summarize content check issues, most severe first, as plain text.
 */
function ai_content_audit_issues_reason(array $issues) {
  $order = ['high' => 0, 'medium' => 1, 'low' => 2];
  usort($issues, function ($a, $b) use ($order) {
    return ($order[$a['severity']] ?? 3) <=> ($order[$b['severity']] ?? 3);
  });
  $reason = '"' . truncate_utf8($issues[0]['quote'], 160, TRUE, TRUE) . '": ' . $issues[0]['explanation'];
  if (count($issues) > 1) {
    $reason .= ' ' . format_plural(count($issues) - 1, '1 more issue.', '@count more issues.');
  }
  return $reason;
}

/**
 * Re-assess a page's newest score row after its evidence changes.
 *
 * The review decision and its date stay as they are.
 */
function ai_content_audit_reassess_node($nid) {
  if (!db_field_exists('ai_content_audit_node_score', 'reason')) {
    return;
  }
  $row = db_query(
    'SELECT * FROM {ai_content_audit_node_score} WHERE nid = :nid ORDER BY sid DESC LIMIT 1',
    [':nid' => (int) $nid]
  )->fetchAssoc();
  if (!$row) {
    return;
  }
  $assessed = ai_content_audit_assess_scores($row['run_id'], [(int) $nid => $row]);
  $fields = ['rot_type', 'recommended_action', 'reason', 'composite_score', 'similar_nid'];
  db_update('ai_content_audit_node_score')
    ->fields(array_intersect_key($assessed[(int) $nid], array_flip($fields)))
    ->condition('sid', $row['sid'])
    ->execute();
}

/**
 * Return imported pageviews for matched paths, keyed by node ID.
 *
 * Omit nodes with no matching record to distinguish unknown traffic from zero.
 */
function ai_content_audit_get_node_pageviews(array $nids) {
  $views = [];
  if (empty($nids) || !db_table_exists('ai_content_audit_traffic')) {
    return $views;
  }
  if (!db_query('SELECT COUNT(*) FROM {ai_content_audit_traffic}')->fetchField()) {
    return $views;
  }

  $sources = array_map(function ($nid) { return 'node/' . $nid; }, $nids);
  $aliases = db_query(
    'SELECT source, alias FROM {url_alias} WHERE source IN (:sources)',
    [':sources' => $sources]
  )->fetchAllKeyed();
  $paths = [];
  foreach ($nids as $nid) {
    $paths[(int) $nid] = ['/node/' . $nid];
    $source = 'node/' . $nid;
    if (!empty($aliases[$source])) {
      $paths[(int) $nid][] = '/' . ltrim($aliases[$source], '/');
    }
  }
  $all_paths = array_values(array_unique(array_merge(...array_values($paths))));
  $traffic = db_query(
    'SELECT path, pageviews FROM {ai_content_audit_traffic} WHERE path IN (:paths)',
    [':paths' => $all_paths]
  )->fetchAllKeyed();
  foreach ($paths as $nid => $node_paths) {
    foreach ($node_paths as $path) {
      if (isset($traffic[$path])) {
        $views[$nid] = max($views[$nid] ?? 0, (int) $traffic[$path]);
      }
    }
  }
  return $views;
}

/**
 * Update composite scores for clusters in a run.
 */
function ai_content_audit_rank_clusters($run_id) {
  $weights = ai_content_audit_get_priority_weights();

  $result = db_query(
    'SELECT cid, similarity_score, traffic_score, age_score FROM {ai_content_audit_cluster} WHERE run_id = :rid',
    [':rid' => $run_id]
  );
  foreach ($result as $row) {
    $composite = round(
      ($row->similarity_score * $weights['similarity']) +
      ($row->age_score * $weights['age']) +
      ($row->traffic_score * $weights['traffic']),
      4
    );
    // Priority is useful for ordering related-content review, but it does not
    // establish a canonical page or prove that members are duplicates. ROT
    // classification and consolidation targets require editorial evidence.
    db_update('ai_content_audit_cluster')
      ->fields([
        'composite_score' => $composite,
      ])
      ->condition('cid', $row->cid)
      ->execute();
  }
}
