#if IOS || MACCATALYST
using Foundation;
using Microsoft.Maui;

namespace DncDbg.MauiTestApp;

[Register("SceneDelegate")]
public class SceneDelegate : MauiUISceneDelegate;
#endif
