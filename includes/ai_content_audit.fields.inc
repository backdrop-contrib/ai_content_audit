<?php

/**
 * @file
 * Field-level helpers for AI Content Audit.
 *
 * Pure functions that read or write text-bearing fields on a node or its
 * attached paragraph items. Extracted from ai_content_audit.tools.inc so the
 * LLM auto-draft pipeline (llm.inc) can consume them without pulling in the
 * full agent-tool surface.
 *
 * Both writers (set_text_field_value, set_paragraph_target_value) are entity-
 * type aware: passing 'node' for a paragraphs_item makes field_language() →
 * entity_extract_ids() throw EntityMalformedException, which would otherwise
 * silently break every paragraph-targeted AI proposal.
 *
 * Used by:
 *   - tools.inc (audit_get_node_content, audit_propose_edit execute callbacks)
 *   - llm.inc   (auto-draft canonical edit pipeline)
 */

/**
 * Normalize rich text into comparable plain text.
 */
function ai_content_audit_normalize_text_for_compare($text) {
  $text = is_string($text) ? $text : '';
  $text = strip_tags($text);
  $text = html_entity_decode($text, ENT_QUOTES, 'UTF-8');
  $text = preg_replace('/\s+/u', ' ', $text);
  return trim($text);
}

/**
 * Collect the text used to measure and preview a node during an audit scan.
 *
 * This follows the same editable-field and paragraph discovery rules used by
 * the draft editor. Some Backdrop sites store article copy in paragraph
 * fields instead of the conventional node body field.
 */
function ai_content_audit_get_node_audit_text($nid) {
  $cache = &backdrop_static(__FUNCTION__, []);

  $nid = (int) $nid;
  if (isset($cache[$nid])) {
    return $cache[$nid];
  }

  $node = node_load($nid);
  if (!$node) {
    return $cache[$nid] = '';
  }

  $parts = [];
  $fields = ai_content_audit_collect_editable_text_fields($node);
  foreach ($fields as $field_name => $value) {
    if (substr($field_name, -8) === '__format' || substr($field_name, -9) === '__summary') {
      continue;
    }
    if (is_string($value) && trim($value) !== '') {
      $parts[] = $value;
    }
  }

  foreach (ai_content_audit_collect_paragraph_text_targets($node) as $target) {
    if (!empty($target['value'])) {
      $parts[] = $target['value'];
    }
  }

  return $cache[$nid] = ai_content_audit_normalize_text_for_compare(implode("\n\n", $parts));
}

/**
 * Return the normalized editable text length used by canonical selection.
 */
function ai_content_audit_get_node_audit_text_length($nid) {
  return backdrop_strlen(ai_content_audit_get_node_audit_text($nid));
}

/**
 * Return a strict content fingerprint for duplicate detection.
 *
 * Titles alone are never sufficient. An empty body produces no fingerprint so
 * similarly titled pages cannot be promoted to exact duplicates by accident.
 */
function ai_content_audit_get_node_audit_fingerprint($nid) {
  $node = node_load((int) $nid);
  $text = ai_content_audit_get_node_audit_text($nid);
  if (!$node || $text === '') {
    return '';
  }
  $title = ai_content_audit_normalize_text_for_compare($node->title);
  return hash('sha256', $title . "\n" . $text);
}

/**
 * Hash live values that an inactive draft could replace on activation.
 *
 * An editor can update the active revision without creating a new VID.
 */
function ai_content_audit_revision_fingerprint(Node $node) {
  $values = [
    'title' => $node->title,
    'uid' => $node->uid,
    'status' => $node->status,
    'promote' => $node->promote,
    'sticky' => $node->sticky,
    'langcode' => $node->langcode,
    'created' => $node->created,
    'changed' => $node->changed,
  ];
  $fields = field_info_instances('node', $node->type);
  ksort($fields);
  foreach ($fields as $field_name => $instance) {
    $values['fields'][$field_name] = $node->{$field_name} ?? [];
  }
  foreach (ai_content_audit_revision_paragraphs('node', $node) as $item_id => $revision_id) {
    $paragraph = paragraphs_item_revision_load($revision_id);
    if ($paragraph) {
      $fields = field_info_instances('paragraphs_item', $paragraph->bundle);
      ksort($fields);
      foreach ($fields as $field_name => $instance) {
        $values['paragraphs'][$item_id][$field_name] = $paragraph->{$field_name} ?? [];
      }
    }
  }
  return hash('sha256', serialize($values));
}

/**
 * Collect editable text fields from a node (or paragraph entity).
 *
 * Pass $entity_type 'paragraphs_item' for paragraph items — they carry their
 * bundle in $entity->bundle, not $entity->type, so treating them as nodes
 * silently returns no fields.
 */
function ai_content_audit_collect_editable_text_fields($node, $entity_type = 'node') {
  $fields = [];
  list(, , $bundle) = entity_extract_ids($entity_type, $node);
  $field_instances = field_info_instances($entity_type, $bundle);

  foreach ($field_instances as $field_name => $instance) {
    $field_info = field_info_field($field_name);
    if (empty($field_info) || !in_array($field_info['type'], ['text', 'text_long', 'text_with_summary'], TRUE)) {
      continue;
    }
    $lang = field_language($entity_type, $node, $field_name);
    if (!isset($lang) || $lang === FALSE) {
      $lang = LANGUAGE_NONE;
    }
    if (empty($node->{$field_name}[$lang][0]['value'])) {
      continue;
    }
    $fields[$field_name] = $node->{$field_name}[$lang][0]['value'];
    if ($field_info['type'] === 'text_with_summary') {
      $fields[$field_name . '__format'] = isset($node->{$field_name}[$lang][0]['format']) ? $node->{$field_name}[$lang][0]['format'] : '';
      $fields[$field_name . '__summary'] = isset($node->{$field_name}[$lang][0]['summary']) ? $node->{$field_name}[$lang][0]['summary'] : '';
    }
  }

  return $fields;
}

/**
 * Collect editable text targets from paragraph items attached to a node.
 */
function ai_content_audit_collect_paragraph_text_targets($node) {
  if (!module_exists('paragraphs')) {
    return [];
  }

  $targets = [];
  $field_instances = field_info_instances('node', $node->type);
  foreach ($field_instances as $field_name => $instance) {
    $field_info = field_info_field($field_name);
    if (empty($field_info) || $field_info['type'] !== 'paragraphs') {
      continue;
    }
    $lang = field_language('node', $node, $field_name);
    if (!isset($lang) || $lang === FALSE) {
      $lang = LANGUAGE_NONE;
    }
    if (empty($node->{$field_name}[$lang]) || !is_array($node->{$field_name}[$lang])) {
      continue;
    }

    foreach ($node->{$field_name}[$lang] as $delta => $item) {
      if (empty($item['revision_id'])) {
        continue;
      }
      $paragraph = paragraphs_item_revision_load((int) $item['revision_id']);
      if (!$paragraph) {
        continue;
      }
      $paragraph_fields = ai_content_audit_collect_editable_text_fields($paragraph, 'paragraphs_item');
      if (empty($paragraph_fields)) {
        continue;
      }
      $primary_field = ai_content_audit_pick_primary_edit_field($paragraph, $paragraph_fields, 'paragraphs_item');
      if (!$primary_field || empty($paragraph_fields[$primary_field])) {
        continue;
      }
      $targets[] = [
        'target_type' => 'paragraph_field',
        'host_field' => $field_name,
        'host_langcode' => $lang,
        'delta' => (int) $delta,
        'item_id' => (int) $paragraph->item_id,
        'revision_id' => (int) $paragraph->revision_id,
        'paragraph_bundle' => $paragraph->bundle,
        'field_name' => $primary_field,
        'value' => $paragraph_fields[$primary_field],
        'summary' => isset($paragraph_fields[$primary_field . '__summary']) ? $paragraph_fields[$primary_field . '__summary'] : '',
      ];
    }
  }

  return $targets;
}

/**
 * Pick the primary editable text field for a node.
 */
function ai_content_audit_pick_primary_edit_field($node, array $fields = [], $entity_type = 'node') {
  if (empty($fields)) {
    $fields = ai_content_audit_collect_editable_text_fields($node, $entity_type);
  }
  if (isset($fields['body'])) {
    return 'body';
  }

  $best_field = '';
  $best_length = 0;
  foreach ($fields as $field_name => $value) {
    if (!is_string($value) || substr($field_name, -8) === '__format' || substr($field_name, -9) === '__summary') {
      continue;
    }
    $length = backdrop_strlen(trim($value));
    if ($length > $best_length) {
      $best_length = $length;
      $best_field = $field_name;
    }
  }

  return $best_field;
}

/**
 * Pick the best editable target for a node or one of its paragraphs.
 */
function ai_content_audit_pick_primary_edit_target($node, array $fields = [], array $paragraph_targets = []) {
  if (empty($fields)) {
    $fields = ai_content_audit_collect_editable_text_fields($node);
  }
  if (empty($paragraph_targets)) {
    $paragraph_targets = ai_content_audit_collect_paragraph_text_targets($node);
  }

  $node_field = ai_content_audit_pick_primary_edit_field($node, $fields);
  if ($node_field && (!$paragraph_targets || !ai_content_audit_field_is_hidden($node, $node_field))) {
    return [
      'target_type' => 'node_field',
      'field_name' => $node_field,
      'value' => isset($fields[$node_field]) ? $fields[$node_field] : '',
      'summary' => isset($fields[$node_field . '__summary']) ? $fields[$node_field . '__summary'] : '',
    ];
  }

  $preferred = [];
  foreach ($paragraph_targets as $target) {
    if ($target['paragraph_bundle'] === 'body' && $target['field_name'] === 'field_body_paragraph') {
      return $target;
    }
    $preferred[] = $target;
  }

  if (empty($preferred)) {
    return [];
  }

  usort($preferred, function ($a, $b) {
    return backdrop_strlen($b['value']) - backdrop_strlen($a['value']);
  });

  return reset($preferred);
}

/**
 * Check whether a node field is hidden on the full page.
 */
function ai_content_audit_field_is_hidden($node, $field_name) {
  $instance = field_info_instance('node', $field_name, $node->type);
  return !$instance || field_get_display($instance, 'full', $node)['type'] === 'hidden';
}

/**
 * List every text field an AI draft may edit on a node and its paragraphs.
 *
 * When paragraphs hold the page text, a hidden node field is listed only if it
 * is a copy of a paragraph, so that both can change together.
 *
 * @return array
 *   Targets in the shape of ai_content_audit_pick_primary_edit_target(), with
 *   the primary target first.
 */
function ai_content_audit_edit_targets($node) {
  $fields = ai_content_audit_collect_editable_text_fields($node);
  $paragraphs = ai_content_audit_collect_paragraph_text_targets($node);
  $primary = ai_content_audit_pick_primary_edit_target($node, $fields, $paragraphs);
  $targets = $paragraphs;
  $paragraph_text = array_map('ai_content_audit_normalize_text_for_compare', array_column($paragraphs, 'value'));
  foreach ($fields as $field_name => $value) {
    if (substr($field_name, -8) !== '__format' && substr($field_name, -9) !== '__summary') {
      if ($paragraphs && ai_content_audit_field_is_hidden($node, $field_name)
        && !in_array(ai_content_audit_normalize_text_for_compare($value), $paragraph_text, TRUE)) {
        continue;
      }
      $targets[] = [
        'target_type' => 'node_field',
        'field_name' => $field_name,
        'value' => $value,
        'summary' => $fields[$field_name . '__summary'] ?? '',
      ];
    }
  }
  usort($targets, function ($a, $b) use ($primary) {
    return ($b == $primary) <=> ($a == $primary);
  });
  return $targets;
}

/**
 * Identify an edit target within its page.
 */
function ai_content_audit_target_key(array $target) {
  return $target['target_type'] === 'paragraph_field' ? 'paragraph:' . $target['item_id'] : 'field:' . $target['field_name'];
}

/**
 * Apply text replacements to whichever field of a page holds each passage.
 *
 * Fields with the same text are copies of each other, such as a hidden body
 * kept beside its paragraph. They change together, or a reader could still see
 * the old text.
 *
 * @param array $targets
 *   Targets from ai_content_audit_edit_targets().
 * @param array $edits
 *   Arrays with 'find' and 'replace'.
 * @param string $known_text
 *   Text besides the page itself that may supply link addresses.
 *
 * @return array
 *   - values: new field values keyed by target key, changed targets only.
 *   - applied: the edits used.
 *   - rejected: reasons keyed by the position of the edit in $edits.
 */
function ai_content_audit_apply_page_edits(array $targets, array $edits, $known_text = '') {
  $groups = [];
  foreach ($targets as $target) {
    $text = ai_content_audit_normalize_text_for_compare($target['value']);
    $groups[$text][ai_content_audit_target_key($target)] = $target['value'];
    $known_text .= "\n" . $target['value'];
  }
  $groups = array_values($groups);

  $assigned = [];
  $rejected = [];
  foreach ($edits as $key => $edit) {
    $find = is_array($edit) && is_string($edit['find'] ?? NULL) ? $edit['find'] : '';
    $matches = array_keys(array_filter($groups, function ($values) use ($find) {
      foreach ($values as $value) {
        if ($find !== '' && strpos($value, $find) !== FALSE) {
          return TRUE;
        }
      }
      return FALSE;
    }));
    if (count($matches) > 1) {
      $rejected[$key] = 'The "find" passage appears in more than one field. Include more of the surrounding text.';
    }
    elseif (!$matches) {
      $rejected[$key] = 'The "find" passage is not in the field source.';
    }
    else {
      $assigned[$matches[0]][$key] = $edit;
    }
  }

  $values = [];
  $applied = [];
  foreach ($assigned as $group => $group_edits) {
    // An edit must work in every copy, or the copies would no longer match.
    foreach ($groups[$group] as $value) {
      $refused = ai_content_audit_apply_text_edits($value, $group_edits, $known_text)['rejected'];
      $rejected += $refused;
      $group_edits = array_diff_key($group_edits, $refused);
    }
    if ($group_edits) {
      foreach ($groups[$group] as $target_key => $value) {
        $values[$target_key] = ai_content_audit_apply_text_edits($value, $group_edits, $known_text)['value'];
      }
      $applied += $group_edits;
    }
  }
  ksort($applied);
  return ['values' => $values, 'applied' => array_values($applied), 'rejected' => $rejected];
}

/**
 * Apply exact text replacements to a raw field value.
 *
 * Everything outside the replaced passages stays byte for byte the same. An
 * edit is rejected when its passage is missing, repeated, or overlaps another
 * edit, or when its markup is not safe.
 *
 * @param string $source
 *   The raw field value.
 * @param array $edits
 *   Arrays with 'find' and 'replace'.
 * @param string $known_text
 *   Other text that may supply link addresses.
 *
 * @return array
 *   - value: the new field value.
 *   - applied: the edits used.
 *   - rejected: reasons keyed by the position of the edit in $edits.
 */
function ai_content_audit_apply_text_edits($source, array $edits, $known_text = '') {
  $source = (string) $source;
  $accepted = [];
  $rejected = [];
  foreach ($edits as $key => $edit) {
    $find = is_array($edit) && is_string($edit['find'] ?? NULL) ? $edit['find'] : '';
    $replace = is_array($edit) && is_string($edit['replace'] ?? NULL) ? $edit['replace'] : NULL;
    if (trim($find) === '' || $replace === NULL || $find === $replace) {
      $rejected[$key] = 'The edit needs a "find" passage and a different "replace" text.';
      continue;
    }
    $start = strpos($source, $find);
    if ($start === FALSE) {
      $rejected[$key] = 'The "find" passage is not in the field source.';
      continue;
    }
    if (strpos($source, $find, $start + 1) !== FALSE) {
      $rejected[$key] = 'The "find" passage appears more than once. Include more of the surrounding text.';
      continue;
    }
    if ($error = ai_content_audit_edit_markup_error(substr($source, 0, $start), $find, $replace, $source . "\n" . $known_text)) {
      $rejected[$key] = $error;
      continue;
    }
    $end = $start + strlen($find);
    foreach ($accepted as $other) {
      if ($start < $other['end'] && $other['start'] < $end) {
        $rejected[$key] = 'The edit overlaps another edit.';
        continue 2;
      }
    }
    $accepted[] = ['start' => $start, 'end' => $end, 'edit' => $edit];
  }

  // Work from the end so that earlier offsets stay valid.
  usort($accepted, function ($a, $b) {
    return $b['start'] <=> $a['start'];
  });
  $value = $source;
  foreach ($accepted as $item) {
    $value = substr_replace($value, $item['edit']['replace'], $item['start'], $item['end'] - $item['start']);
  }
  return [
    'value' => $value,
    'applied' => array_reverse(array_column($accepted, 'edit')),
    'rejected' => $rejected,
  ];
}

/**
 * Explain why a replacement's markup is not safe, or return ''.
 *
 * Text and formatting may change. The replacement must not break the markup
 * around it, drop images or embeds, add markup that Backdrop would filter out,
 * or use an address that is not in $known_text.
 */
function ai_content_audit_edit_markup_error($before, $find, $replace, $known_text) {
  $open = strrpos($before, '<');
  $close = strrpos($before, '>');
  if ($open !== FALSE && ($close === FALSE || $close < $open)) {
    return 'The passage starts inside an HTML tag.';
  }

  $pattern = '/<[^<>]*>/';
  $tags = [];
  foreach (['find' => $find, 'replace' => $replace] as $name => $text) {
    if (strpbrk(preg_replace($pattern, '', $text), '<>') !== FALSE) {
      return 'The edit contains an incomplete HTML tag.';
    }
    preg_match_all($pattern, $text, $matches);
    $tags[$name] = $matches[0];
  }
  if ($tags['find'] === $tags['replace']) {
    return '';
  }

  foreach ($tags as $list) {
    $stack = [];
    foreach ($list as $tag) {
      if (!preg_match('/^<(\/?)([a-z][a-z0-9]*)\b/i', $tag, $match)) {
        return 'The edit contains markup that cannot be changed.';
      }
      $name = strtolower($match[2]);
      if (in_array($name, ['br', 'hr', 'wbr', 'img'], TRUE)) {
        continue;
      }
      if ($match[1] === '') {
        $stack[] = $name;
      }
      elseif (array_pop($stack) !== $name) {
        return 'The edit would leave an HTML tag open or closed twice.';
      }
    }
    if ($stack) {
      return 'The edit would leave an HTML tag open or closed twice.';
    }
  }

  foreach (array_diff($tags['find'], $tags['replace']) as $tag) {
    if (preg_match('/\b(src|data-[a-z-]+)\s*=/i', $tag)) {
      return 'The edit would remove or change an image or embed.';
    }
  }
  $known_text = html_entity_decode($known_text, ENT_QUOTES, 'UTF-8');
  foreach (array_diff($tags['replace'], $tags['find']) as $tag) {
    if (filter_xss_admin($tag) !== $tag) {
      return 'The edit would add markup that is not allowed.';
    }
    if (preg_match_all('/\b(?:href|src)\s*=\s*(?:"([^"]*)"|\'([^\']*)\'|([^\s>]+))/i', $tag, $matches, PREG_SET_ORDER)) {
      foreach ($matches as $match) {
        $address = html_entity_decode(end($match), ENT_QUOTES, 'UTF-8');
        if ($address === '' || strpos($known_text, $address) === FALSE) {
          return 'The edit would add a link address that is not on the page or in the request.';
        }
      }
    }
  }
  return '';
}

/**
 * Set a text field value on an entity.
 *
 * Used for both node fields and paragraphs_item fields. The entity_type
 * argument is required for the latter — passing 'node' for a paragraphs_item
 * makes field_language() → entity_extract_ids() throw EntityMalformedException
 * because the paragraph object doesn't carry the node bundle key.
 */
function ai_content_audit_set_text_field_value(&$entity, $field_name, $value, $summary = NULL, $entity_type = 'node') {
  [, , $bundle] = entity_extract_ids($entity_type, $entity);
  if (!$field_name || !field_info_instance($entity_type, $field_name, $bundle)) {
    return FALSE;
  }
  if (empty($entity->{$field_name})) {
    $entity->{$field_name} = [];
  }
  $lang = field_language($entity_type, $entity, $field_name);
  if (!isset($lang) || $lang === FALSE) {
    $lang = LANGUAGE_NONE;
  }

  $field_info = field_info_field($field_name);
  if (empty($field_info) || !in_array($field_info['type'], ['text', 'text_long', 'text_with_summary'], TRUE)) {
    return FALSE;
  }

  if (empty($entity->{$field_name}[$lang][0]) || !is_array($entity->{$field_name}[$lang][0])) {
    $entity->{$field_name}[$lang][0] = [];
  }

  $entity->{$field_name}[$lang][0]['value'] = $value;
  if ($field_info['type'] === 'text_with_summary' && $summary !== NULL) {
    $entity->{$field_name}[$lang][0]['summary'] = $summary;
  }

  return TRUE;
}

/**
 * Apply a proposed change to a paragraph-backed text field on a node.
 *
 * Loads the paragraph at its current revision, writes the new text, and
 * stages a new paragraph revision (saved when the host node is saved). The
 * caller must call node_save() afterwards to actually persist the new
 * paragraph + node revision.
 */
function ai_content_audit_set_paragraph_target_value(&$node, array $target_context, $value, $summary = NULL) {
  if (
    empty($target_context['host_field']) ||
    !isset($target_context['delta']) ||
    empty($target_context['revision_id']) ||
    empty($target_context['field_name'])
  ) {
    return FALSE;
  }

  $paragraph = paragraphs_item_revision_load((int) $target_context['revision_id']);
  if (!$paragraph) {
    return FALSE;
  }
  $paragraph = clone $paragraph;

  if (!ai_content_audit_set_text_field_value($paragraph, $target_context['field_name'], $value, $summary, 'paragraphs_item')) {
    return FALSE;
  }

  $paragraph->revision = TRUE;
  $paragraph->is_new_revision = TRUE;
  $host_field = $target_context['host_field'];
  $lang = !empty($target_context['host_langcode']) ? $target_context['host_langcode'] : LANGUAGE_NONE;
  $delta = (int) $target_context['delta'];

  if (!isset($node->{$host_field}[$lang])) {
    $node->{$host_field}[$lang] = [];
  }

  $node->{$host_field}[$lang][$delta] = [
    'entity' => $paragraph,
    'value' => $paragraph->item_id,
    'revision_id' => $paragraph->revision_id,
  ];

  return TRUE;
}
