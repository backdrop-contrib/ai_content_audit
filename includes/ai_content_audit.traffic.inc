<?php

/**
 * @file
 * Traffic data for AI Content Audit: storage and the Google Analytics import.
 *
 * Scoring reads the ai_content_audit_traffic table only, so every source (CSV
 * upload, Google Analytics, another module) ends in
 * ai_content_audit_save_traffic().
 */

/**
 * Seconds between automatic Google Analytics imports.
 */
define('AI_CONTENT_AUDIT_TRAFFIC_INTERVAL', 86400);

/**
 * Seconds to wait before cron retries a failed import.
 */
define('AI_CONTENT_AUDIT_TRAFFIC_RETRY', 3600);

/**
 * Replace the stored traffic data.
 *
 * @param array $views
 *   Pageviews keyed by site path, for example ['/about' => 120]. Paths that
 *   differ only by a trailing slash are added together.
 * @param string $source
 *   Where the data came from: 'csv', 'ga4', or a name chosen by the caller.
 *
 * @return int
 *   The number of paths stored. When there is nothing usable to store, this is
 *   0 and the existing data stays.
 */
function ai_content_audit_save_traffic(array $views, $source) {
  $rows = [];
  foreach ($views as $path => $count) {
    $path = (string) $path;
    // Four-byte characters do not fit databases that use utf8 (utf8mb3).
    if ($path === '' || $path[0] !== '/' || backdrop_strlen($path) > 512 || preg_match('/[\x{10000}-\x{10FFFF}]/u', $path)) {
      continue;
    }
    $path = rtrim($path, '/') ?: '/';
    $rows[$path] = ($rows[$path] ?? 0) + max(0, (int) $count);
  }
  if (!$rows) {
    return 0;
  }

  $transaction = db_transaction();
  try {
    // Not db_truncate(): MySQL cannot roll that back.
    db_delete('ai_content_audit_traffic')->execute();
    foreach (array_chunk($rows, 500, TRUE) as $chunk) {
      $insert = db_insert('ai_content_audit_traffic')->fields(['path', 'pageviews', 'uploaded']);
      foreach ($chunk as $path => $count) {
        $insert->values([$path, $count, REQUEST_TIME]);
      }
      $insert->execute();
    }
  }
  catch (Exception $e) {
    $transaction->rollback();
    throw $e;
  }
  unset($transaction);

  config('ai_content_audit.settings')
    ->set('traffic_uploaded', REQUEST_TIME)
    ->set('traffic_path_count', count($rows))
    ->set('traffic_loaded_from', $source)
    ->save();
  return count($rows);
}

/**
 * Import pageviews from Google Analytics when the stored data is a day old.
 */
function ai_content_audit_cron_refresh_traffic() {
  $config = config('ai_content_audit.settings');
  if ($config->get('traffic_source') !== 'ga4') {
    return;
  }
  $fresh = $config->get('traffic_loaded_from') === 'ga4'
    && REQUEST_TIME - (int) $config->get('traffic_uploaded') < AI_CONTENT_AUDIT_TRAFFIC_INTERVAL;
  if ($fresh || REQUEST_TIME - (int) state_get('ai_content_audit_traffic_attempt', 0) < AI_CONTENT_AUDIT_TRAFFIC_RETRY) {
    return;
  }
  try {
    $count = ai_content_audit_refresh_traffic();
    watchdog('ai_content_audit', 'Imported pageviews for @count path(s) from Google Analytics.', ['@count' => $count]);
  }
  catch (Exception $e) {
    watchdog('ai_content_audit', 'The Google Analytics import failed. The previous traffic data is still in use. @message', ['@message' => $e->getMessage()], WATCHDOG_ERROR);
  }
}

/**
 * Import pageviews from Google Analytics with the saved settings.
 *
 * @return int
 *   The number of paths stored.
 *
 * @throws Exception
 *   When the import fails. The existing data stays.
 */
function ai_content_audit_refresh_traffic() {
  state_set('ai_content_audit_traffic_attempt', REQUEST_TIME);
  $config = config('ai_content_audit.settings');
  $key = $config->get('ga4_key');
  $credentials = $key ? json_decode((string) key_get_key_value($key), TRUE) : NULL;
  if (empty($credentials['client_email']) || empty($credentials['private_key'])) {
    throw new Exception('The selected key is not a Google service account JSON key.');
  }
  $views = ai_content_audit_ga4_fetch($credentials, $config->get('ga4_property_id'), (int) $config->get('ga4_days') ?: 365);
  $count = ai_content_audit_save_traffic($views, 'ga4');
  if (!$count) {
    throw new Exception('Google Analytics returned no page data for this property and period.');
  }
  return $count;
}

/**
 * Fetch pageviews by path from the Google Analytics Data API.
 *
 * @param array $credentials
 *   A decoded service account key with client_email and private_key.
 * @param string $property_id
 *   The numeric GA4 property ID.
 * @param int $days
 *   How many full days to include, ending yesterday.
 *
 * @return array
 *   Pageviews keyed by path.
 *
 * @throws Exception
 */
function ai_content_audit_ga4_fetch(array $credentials, $property_id, $days) {
  if (!preg_match('/^\d+$/', (string) $property_id)) {
    throw new Exception('The GA4 property ID must be a number.');
  }
  $token = ai_content_audit_ga4_access_token($credentials);
  $limit = 100000;
  $offset = 0;
  $views = [];
  do {
    $report = ai_content_audit_ga4_request('https://analyticsdata.googleapis.com/v1beta/properties/' . $property_id . ':runReport', [
      'headers' => ['Authorization' => 'Bearer ' . $token, 'Content-Type' => 'application/json'],
      'data' => json_encode([
        'dateRanges' => [['startDate' => $days . 'daysAgo', 'endDate' => 'yesterday']],
        'dimensions' => [['name' => 'pagePath']],
        'metrics' => [['name' => 'screenPageViews']],
        // A fixed order keeps pages of results from overlapping.
        'orderBys' => [['dimension' => ['dimensionName' => 'pagePath']]],
        'limit' => $limit,
        'offset' => $offset,
      ]),
    ]);
    $rows = $report['rows'] ?? [];
    foreach ($rows as $row) {
      $path = $row['dimensionValues'][0]['value'] ?? '';
      $views[$path] = ($views[$path] ?? 0) + (int) ($row['metricValues'][0]['value'] ?? 0);
    }
    $offset += $limit;
  } while ($rows && $offset < (int) ($report['rowCount'] ?? 0));
  return $views;
}

/**
 * Exchange a service account key for a read-only Analytics access token.
 */
function ai_content_audit_ga4_access_token(array $credentials) {
  // The key file also names a token address. Use the fixed one, so that an
  // edited key cannot send the signed request to another server.
  $url = 'https://oauth2.googleapis.com/token';
  $encode = function ($data) {
    return rtrim(strtr(base64_encode($data), '+/', '-_'), '=');
  };
  $now = time();
  $unsigned = $encode(json_encode(['alg' => 'RS256', 'typ' => 'JWT'])) . '.' . $encode(json_encode([
    'iss' => $credentials['client_email'],
    'scope' => 'https://www.googleapis.com/auth/analytics.readonly',
    'aud' => $url,
    'iat' => $now,
    'exp' => $now + 3600,
  ]));
  $private_key = openssl_pkey_get_private($credentials['private_key']);
  if (!$private_key || !openssl_sign($unsigned, $signature, $private_key, OPENSSL_ALGO_SHA256)) {
    throw new Exception('The private key in the service account JSON is not valid.');
  }
  $response = ai_content_audit_ga4_request($url, [
    'headers' => ['Content-Type' => 'application/x-www-form-urlencoded'],
    'data' => http_build_query([
      'grant_type' => 'urn:ietf:params:oauth:grant-type:jwt-bearer',
      'assertion' => $unsigned . '.' . $encode($signature),
    ], '', '&'),
  ]);
  if (empty($response['access_token'])) {
    throw new Exception('Google did not return an access token.');
  }
  return $response['access_token'];
}

/**
 * Send a POST request to Google and return the decoded JSON.
 */
function ai_content_audit_ga4_request($url, array $options) {
  $response = backdrop_http_request($url, $options + ['method' => 'POST', 'timeout' => 60, 'max_redirects' => 0]);
  $data = json_decode($response->data ?? '', TRUE);
  if ((int) $response->code !== 200 || !is_array($data)) {
    // The Data API nests its message; the token service uses plain strings.
    $detail = $data['error']['message'] ?? $data['error_description'] ?? $response->error ?? 'Unexpected response';
    throw new Exception(format_string('Google request failed (@code): @detail', [
      '@code' => $response->code,
      '@detail' => is_string($detail) ? $detail : 'Unexpected response',
    ]));
  }
  return $data;
}
