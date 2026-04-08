<?php
/** Support page (members only). */
$base = $basePath ?? '';
?>
<div class="wrap">
  <header class="portal-page-header">
  <h1>Support</h1>
  <p class="subtitle">Contact us with questions or issues. Members only.</p>
  </header>
  <div id="noauth" class="msg msg-error hidden">Not signed in. <a href="<?= $base ?>/login" style="color:#fca5a5">Sign in</a> first to send a message.</div>
  <div id="authed" class="hidden">
    <div class="card">
      <h3>Send a message</h3>
      <p class="text-muted mb-1">We will reply to your account email. Limited to 5 messages per hour.</p>
      <label for="supportSubject">Subject</label>
      <input id="supportSubject" placeholder="Brief summary of your question or issue">
      <label for="supportBody" class="mt-1">Message</label>
      <textarea id="supportBody" rows="6" placeholder="Describe your question or issue in detail..."></textarea>
      <label for="supportAttachment" class="mt-1">Attachment (optional)</label>
      <input type="file" id="supportAttachment" class="support-file-input" accept="image/jpeg,image/png,image/gif,image/webp,.jpg,.jpeg,.png,.gif,.webp,.txt,text/plain">
      <p class="text-muted mb-1" style="font-size:.82rem">Images (JPEG, PNG, GIF, WebP) or plain text (.txt) only. Max 2 MB. One file per message.</p>
      <button type="button" id="supportSendBtn">Send</button>
    </div>
  </div>
</div>
<?php
$GLOBALS['support_script'] = <<<'SCRIPT'
<script>
var setMsg = window.setMsg || function(t,c){};
async function load(){
  var j = await window.api('/api/account/me');
  if (j.redirecting) return;
  var noauth = document.getElementById('noauth');
  var authed = document.getElementById('authed');
  if(j.error || j.unauthorized){
    if(noauth){ noauth.classList.remove('hidden'); noauth.innerHTML = 'Not signed in. <a href="' + (window.BSAFE_BASE_PATH || '') + '/login" style="color:#fca5a5">Sign in</a> first to send a message.'; }
    if(authed) authed.classList.add('hidden');
    return;
  }
  if(noauth) noauth.classList.add('hidden');
  if(authed) authed.classList.remove('hidden');
}
async function sendSupport(){
  var subj=document.getElementById('supportSubject');
  var body=document.getElementById('supportBody');
  var fileEl=document.getElementById('supportAttachment');
  var btn=document.getElementById('supportSendBtn');
  if(!subj||!body)return;
  var s=String(subj.value||'').trim();
  var b=String(body.value||'').trim();
  if(!s){setMsg('Enter a subject.','error');return;}
  if(!b){setMsg('Enter your message.','error');return;}
  if(btn)btn.disabled=true;
  try{
    var base=window.BSAFE_BASE_PATH||'';
    var csrfEl=document.querySelector('meta[name="csrf-token"]');
    var headers={};
    if(csrfEl&&csrfEl.content)headers['X-CSRF-Token']=csrfEl.content;
    var fd=new FormData();
    fd.append('subject',s);
    fd.append('body',b);
    if(csrfEl&&csrfEl.content)fd.append('_csrf',csrfEl.content);
    if(fileEl&&fileEl.files&&fileEl.files.length)fd.append('attachment',fileEl.files[0]);
    var res=await fetch(base+'/api/support/send',{method:'POST',credentials:'same-origin',headers:headers,body:fd});
    var r={};
    try{r=await res.json();}catch(_){r={error:'Bad response from server.'};}
    if(res.ok&&r.status==='ok'){
      setMsg('Message sent. We will reply to your account email.','success');
      subj.value='';body.value='';
      if(fileEl)fileEl.value='';
    }else{
      setMsg(r.error||('Failed to send ('+res.status+').'),'error');
    }
  }catch(e){
    setMsg(e&&e.message?e.message:'Failed to send.','error');
  }
  if(btn)btn.disabled=false;
}
load();
var btn=document.getElementById('supportSendBtn');
if(btn)btn.addEventListener('click',sendSupport);
</script>
SCRIPT;
