<?php
declare(strict_types=1);

$js = dirname(__DIR__) . '/public/js/account.js';
if (!is_file($js)) {
    fwrite(STDERR, "account.js missing\n");
    exit(1);
}
$src = (string) file_get_contents($js);
$checks = [
    'initAccountTabs',
    'initAccountPage',
    'readServerOverview',
    'function load(',
];
foreach ($checks as $needle) {
    if (strpos($src, $needle) === false) {
        fwrite(STDERR, "account.js missing: {$needle}\n");
        exit(1);
    }
}
if (strpos($src, '<?') !== false) {
    fwrite(STDERR, "account.js contains PHP tags\n");
    exit(1);
}
echo "account_js_test: OK\n";
