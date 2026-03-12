<?php
/** Support page (members only). */
$base = $basePath ?? '';
?>
<div class="wrap">
  <h1>Support</h1>
  <p class="subtitle">Contact us with questions or issues. Members only.</p>
  <div id="noauth" class="msg msg-error hidden">Not signed in. <a href="<?= $base ?>/login" style="color:#fca5a5">Sign in</a> first to send a message.</div>
  <div id="authed" class="hidden">
    <div class="card">
      <h3>Send a message</h3>
      <p class="text-muted mb-1">We will reply to your account email. Limited to 5 messages per hour.</p>
      <label for="supportSubject">Subject</label>
      <input id="supportSubject" placeholder="Brief summary of your question or issue">
      <label for="supportBody" class="mt-1">Message</label>
      <textarea id="supportBody" rows="6" placeholder="Describe your question or issue in detail..."></textarea>
      <button id="supportSendBtn">Send</button>
    </div>
  </div>
</div>
<?php
$GLOBALS['support_script'] = <<<'SCRIPT'
<script>
var setMsg = window.setMsg || function(t,c){};
async function load(){
  var j = await window.api('/api/account/me');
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
  var btn=document.getElementById('supportSendBtn');
  if(!subj||!body)return;
  var s=String(subj.value||'').trim();
  var b=String(body.value||'').trim();
  if(!s){setMsg('Enter a subject.','error');return;}
  if(!b){setMsg('Enter your message.','error');return;}
  if(btn)btn.disabled=true;
  try{
    var r=await window.api('/api/support/send','POST',{subject:s,body:b});
    if(r.status==='ok'){
      setMsg('Message sent. We will reply to your account email.','success');
      subj.value='';body.value='';
    }else{
      setMsg(r.error||'Failed to send.','error');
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
