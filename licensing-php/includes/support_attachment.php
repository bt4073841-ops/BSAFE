<?php
/**
 * Support form attachment: validate uploaded image or plain text.
 * Uses finfo + getimagesize for images; rejects binary in text.
 */
declare(strict_types=1);

/** Maximum attachment size (2 MiB). */
const BSAFE_SUPPORT_ATTACHMENT_MAX_BYTES = 2097152;

/**
 * @return array{ok:true, filename:string, content:string, mime:string}|array{ok:false, error:string}
 */
function bsafe_support_process_upload(?array $file): array
{
    if ($file === null || !isset($file['error']) || (int) $file['error'] === UPLOAD_ERR_NO_FILE) {
        return ['ok' => true, 'filename' => '', 'content' => '', 'mime' => ''];
    }
    if ((int) $file['error'] !== UPLOAD_ERR_OK) {
        return ['ok' => false, 'error' => 'Upload failed. Try a smaller file or a different format.'];
    }
    $size = (int) ($file['size'] ?? 0);
    if ($size < 1 || $size > BSAFE_SUPPORT_ATTACHMENT_MAX_BYTES) {
        return ['ok' => false, 'error' => 'Attachment must be between 1 byte and 2 MB.'];
    }
    $tmp = (string) ($file['tmp_name'] ?? '');
    if ($tmp === '' || !is_uploaded_file($tmp)) {
        return ['ok' => false, 'error' => 'Invalid upload.'];
    }
    $raw = @file_get_contents($tmp);
    if ($raw === false || $raw === '') {
        return ['ok' => false, 'error' => 'Could not read the uploaded file.'];
    }
    if (strlen($raw) > BSAFE_SUPPORT_ATTACHMENT_MAX_BYTES) {
        return ['ok' => false, 'error' => 'Attachment too large (max 2 MB).'];
    }

    $finfo = new finfo(FILEINFO_MIME_TYPE);
    $mime = $finfo->file($tmp) ?: 'application/octet-stream';
    // Normalize common variants
    if ($mime === 'image/jpg') {
        $mime = 'image/jpeg';
    }

    $allowedMime = [
        'image/jpeg' => true,
        'image/png' => true,
        'image/gif' => true,
        'image/webp' => true,
        'text/plain' => true,
    ];

    /** @var array{0:int,1:int,2:int}|false $imgProbe */
    $imgProbe = @getimagesizefromstring($raw);
    $typeMap = [
        IMAGETYPE_JPEG => 'image/jpeg',
        IMAGETYPE_PNG => 'image/png',
        IMAGETYPE_GIF => 'image/gif',
        IMAGETYPE_WEBP => 'image/webp',
    ];
    // Browsers and mobile often send application/octet-stream; finfo can be wrong for pasted / "blob" uploads.
    if (empty($allowedMime[$mime]) && $imgProbe !== false) {
        $itProbe = (int) ($imgProbe[2] ?? 0);
        if (!empty($typeMap[$itProbe])) {
            $mime = $typeMap[$itProbe];
        }
    }

    if (empty($allowedMime[$mime])) {
        return ['ok' => false, 'error' => 'Only images (JPEG, PNG, GIF, WebP) or plain text (.txt) are allowed.'];
    }

    $orig = (string) ($file['name'] ?? 'attachment');
    $orig = basename(str_replace(["\0", '/', '\\'], '', $orig));
    $ext = strtolower(pathinfo($orig, PATHINFO_EXTENSION));
    if ($ext === 'jpeg') {
        $ext = 'jpg';
    }

    if (strpos($mime, 'image/') === 0) {
        $info = $imgProbe !== false ? $imgProbe : @getimagesizefromstring($raw);
        if ($info === false) {
            return ['ok' => false, 'error' => 'File is not a valid image.'];
        }
        $it = (int) ($info[2] ?? 0);
        if (empty($typeMap[$it])) {
            return ['ok' => false, 'error' => 'Unsupported image format (use JPEG, PNG, GIF, or WebP).'];
        }
        $mimeFromBytes = $typeMap[$it];
        // Trust decoded pixels over finfo when they disagree (common for octet-stream uploads).
        $mime = $mimeFromBytes;
        $okExt = [
            'image/jpeg' => ['jpg', 'jpeg'],
            'image/png' => ['png'],
            'image/gif' => ['gif'],
            'image/webp' => ['webp'],
        ];
        if ($ext === '') {
            $ext = $mime === 'image/jpeg' ? 'jpg' : ($mime === 'image/png' ? 'png' : ($mime === 'image/gif' ? 'gif' : 'webp'));
        }
        if (!in_array($ext, $okExt[$mime], true)) {
            return ['ok' => false, 'error' => 'Image file extension must match the format (e.g. .png for PNG), or leave the name without an extension.'];
        }
    } else {
        if ($ext === '') {
            $ext = 'txt';
        }
        if ($ext !== 'txt') {
            return ['ok' => false, 'error' => 'Text attachments must use a .txt file (or no extension for plain text).'];
        }
        if (strpos($raw, "\0") !== false) {
            return ['ok' => false, 'error' => 'Text file appears to contain binary data.'];
        }
    }

    $safeBase = preg_replace('/[^a-zA-Z0-9._-]+/', '_', pathinfo($orig, PATHINFO_FILENAME)) ?: 'attachment';
    $safeBase = substr($safeBase, 0, 80);
    $safeFilename = $safeBase . '.' . $ext;

    return ['ok' => true, 'filename' => $safeFilename, 'content' => $raw, 'mime' => $mime];
}
