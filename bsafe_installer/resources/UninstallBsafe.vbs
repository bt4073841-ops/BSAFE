Option Explicit
' Legacy helper (not wired in Product.wxs). Removal from the setup UI uses custom action CA_StartUninstallExisting (cmd + msiexec).
' Kept for reference or manual scripting. UpgradeCode must match Product.wxs / Package.
Const UPGRADE_CODE = "{5888B865-6A70-4532-9398-10C6BE5AB430}"

Function UninstallBsafe(Session)
  Dim productCode, installer, products, p, uc, shell, cmd
  productCode = Session.Property("BSAFE_INSTALLED_PRODUCT_CODE")
  If IsNull(productCode) Then productCode = ""
  productCode = Trim(productCode)

  If Len(productCode) = 0 Then
    On Error Resume Next
    Set installer = CreateObject("WindowsInstaller.Installer")
    If Err.Number <> 0 Then
      UninstallBsafe = 1
      Exit Function
    End If
    Set products = installer.Products
    For Each p In products
      uc = installer.ProductInfo(p, "UpgradeCode")
      If Not IsNull(uc) Then
        uc = Replace(Replace(uc, "{", ""), "}", "")
        If LCase(uc) = "5888b865-6a70-4532-9398-10c6be5ab430" Then
          productCode = p
          Exit For
        End If
      End If
    Next
    On Error Goto 0
  End If

  If Len(productCode) = 0 Then
    UninstallBsafe = 2
    Exit Function
  End If

  Set shell = CreateObject("WScript.Shell")
  cmd = "msiexec.exe /x " & productCode & " /passive"
  shell.Run cmd, 1, False
  UninstallBsafe = 0
End Function
