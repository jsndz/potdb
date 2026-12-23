# Keep potDB JNI entry points from being stripped by R8/ProGuard.
-keep class com.potdb.PotDBNative { *; }
-keep class com.potdb.PotDB { *; }
-keep class com.potdb.PotDBWriter { *; }
-keep class com.potdb.PotDBReader { *; }
-keep class com.potdb.PotDBConst { *; }
-keep class com.potdb.QueryRange2D { *; }
-keep class com.potdb.QueryRange3D { *; }
-keep class com.potdb.QueryResult2D { *; }
-keep class com.potdb.QueryResult3D { *; }
